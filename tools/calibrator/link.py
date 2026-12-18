"""Connection to the logger, on its own thread: over USB, or over its WiFi hotspot.

USB: opened with DTR and RTS held low. Asserting either on open resets the board
(the ESP32-S3's USB-Serial-JTAG treats them as a reset request, and boards with
a USB-serial bridge wire them to EN and GPIO0), which would end any calibration session in
progress and throw away its unsaved values.

WiFi (ESP32-S3 loggers, with the PC on the logger's hotspot): commands go to
GET /rest/<command>, as from the logger's web page, and the '@' lines and
messages that would arrive over USB are fetched from GET /api/at/<n>, the
logger's numbered log of them. Both ways give the rest of the app the same
lines.
"""
from __future__ import annotations

import errno
import queue
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

import serial
import serial.tools.list_ports
from PySide6.QtCore import QObject, QThread, Signal

BAUD = 115200

# The logger's address on its own hotspot.
HOTSPOT_IP = "192.168.4.1"
WIFI_PREFIX = "wifi:"
WIFI_TARGET = WIFI_PREFIX + HOTSPOT_IP
WIFI_POLL_S = 0.7        # how often /api/at is asked for new lines
HTTP_TIMEOUT_S = 4.0


def is_wifi(target: str) -> bool:
    return bool(target) and target.startswith(WIFI_PREFIX)


def describe(target: str) -> str:
    """How a connection target is named in messages."""
    return f"the WiFi hotspot ({target[len(WIFI_PREFIX):]})" if is_wifi(target) else target

# Espressif native USB first (the COSIME ESP32-S3), then common USB-serial
# bridges found on other boards.
PREFERRED_VIDS = (0x303A, 0x1A86, 0x10C4)


def is_logger_vid(vid) -> bool:
    return (vid or 0) in PREFERRED_VIDS


def list_ports() -> list[tuple[str, str, bool]]:
    """(device, description, likely a logger) triples, most likely logger first."""
    ports = list(serial.tools.list_ports.comports())

    def rank(p):
        vid = p.vid or 0
        return PREFERRED_VIDS.index(vid) if vid in PREFERRED_VIDS else len(PREFERRED_VIDS)

    ports.sort(key=lambda p: (rank(p), p.device))
    return [(p.device, p.description or p.device, is_logger_vid(p.vid)) for p in ports]


def open_error(port: str, e: Exception) -> str:
    """The message for a serial port that does not open. On Linux a refused
    port usually means this user is not in the dialout group (Ubuntu, Fedora)."""
    msg = f"Cannot open {port}, retrying: {e}"
    denied = getattr(e, "errno", None) in (errno.EACCES, errno.EPERM) or \
        "permission denied" in str(e).lower()
    if sys.platform.startswith("linux") and denied:
        msg += (". This user may not use serial ports: run "
                "'sudo usermod -aG dialout $USER', then log out and in again.")
    return msg


class _Worker(QObject):
    line = Signal(str)
    state = Signal(bool, str)      # connected?, message

    def __init__(self, port: str):
        super().__init__()
        self.port = port
        self.out: "queue.Queue[str]" = queue.Queue()
        self.running = True

    def _open(self) -> serial.Serial:
        s = serial.Serial()
        s.port = self.port
        s.baudrate = BAUD
        s.timeout = 0.05
        s.write_timeout = 1.0
        s.dtr = False
        s.rts = False
        s.open()
        return s

    def run(self):
        ser = None
        buf = b""
        was_up = False
        told = False            # said once why the port does not open
        while self.running:
            if ser is None:
                try:
                    ser = self._open()
                    buf = b""
                    was_up, told = True, False
                    self.state.emit(True, f"Connected to {self.port}")
                except (serial.SerialException, OSError) as e:
                    if was_up:
                        self.state.emit(False, f"Lost {self.port}, retrying: {e}")
                        was_up, told = False, True
                    elif not told:
                        told = True
                        self.state.emit(False, open_error(self.port, e))
                    time.sleep(1.0)       # USB CDC re-enumerates after a reset
                    continue
            try:
                while not self.out.empty():
                    ser.write((self.out.get_nowait() + "\n").encode("ascii", "replace"))
                chunk = ser.read(ser.in_waiting or 1)
            except (serial.SerialException, OSError) as e:
                try:
                    ser.close()
                except Exception:
                    pass
                ser = None
                self.state.emit(False, f"Lost {self.port}, retrying: {e}")
                was_up, told = False, True
                continue
            if chunk:
                buf += chunk
                while b"\n" in buf:
                    raw, buf = buf.split(b"\n", 1)
                    self.line.emit(raw.decode("utf-8", "replace").rstrip("\r"))
        if ser is not None:
            try:
                ser.close()
            except Exception:
                pass
        self.state.emit(False, "Disconnected")


def parse_at_reply(text: str):
    """Split a /api/at reply into (next, first, more, [(n, line), ...]).

    The first line is "next <n> first <n> more <0|1>"; each other line is a
    line number, a space, and the line. Raises ValueError if it is not that."""
    rows = text.split("\n")
    head = rows[0].split()
    if len(head) != 6 or head[0] != "next" or head[2] != "first" or head[4] != "more":
        raise ValueError(f"not an /api/at reply: {rows[0][:60]!r}")
    nxt, first, more = int(head[1]), int(head[3]), head[5] == "1"
    lines = []
    for row in rows[1:]:
        if not row:
            continue
        num, _, rest = row.partition(" ")
        lines.append((int(num), rest.rstrip("\r")))
    return nxt, first, more, lines


def rest_path(cmd: str) -> str:
    """The /rest URL path for a command, e.g. "cal/zero/co2/1" -> "/rest/cal/zero/co2/1"."""
    return "/rest/" + urllib.parse.quote(cmd.strip(), safe="/:.,-_+")


class _HttpWorker(QObject):
    """The WiFi counterpart of _Worker: same signals, same lines."""
    line = Signal(str)
    state = Signal(bool, str)

    def __init__(self, target: str):
        super().__init__()
        self.host = target[len(WIFI_PREFIX):]
        self.out: "queue.Queue[str]" = queue.Queue()
        self.running = True
        self.next = None        # number of the next log line to fetch

    def _get(self, path: str) -> str:
        with urllib.request.urlopen(f"http://{self.host}{path}", timeout=HTTP_TIMEOUT_S) as r:
            return r.read().decode("utf-8", "replace")

    def _poll(self):
        """Fetch every log line not seen yet and emit them."""
        while self.running:
            nxt, first, more, lines = parse_at_reply(self._get(f"/api/at/{self.next}"))
            if nxt < self.next:
                # The log is numbered afresh after a restart.
                self.line.emit("# The logger has restarted")
                self.next = 1
                continue
            if first > self.next:
                self.line.emit(f"# {first - self.next} lines from the logger were missed "
                               "(it was not asked for them in time)")
            for n, text in lines:
                if n >= self.next:
                    self.line.emit(text)
            self.next = nxt
            if not more:
                return

    def run(self):
        up = False
        told = False            # said once that nothing answers
        last_poll = 0.0
        name = describe(WIFI_PREFIX + self.host)
        while self.running:
            try:
                if not up:
                    # Ask for a line past the end: the reply says where the log
                    # stands, so old lines are not replayed as if new.
                    nxt, _, _, _ = parse_at_reply(self._get("/api/at/4294967295"))
                    self.next = nxt
                    up, told = True, False
                    self.state.emit(True, f"Connected over {name}")
                sent = False
                while self.running and not self.out.empty():
                    self._get(rest_path(self.out.get_nowait()))
                    sent = True
                if sent or time.time() - last_poll >= WIFI_POLL_S:
                    last_poll = time.time()
                    self._poll()
                else:
                    time.sleep(0.05)
            except (urllib.error.URLError, OSError, ValueError) as e:
                why = getattr(e, "reason", e)
                if up:
                    self.state.emit(False, f"Lost {name}, retrying: {why}")
                    up, told = False, True
                elif self.running and not told:
                    told = True
                    self.state.emit(False, f"No logger answers on {name}: {why}. Is this PC "
                                           "on the logger's hotspot? Retrying.")
                for _ in range(20):           # 2 s, but stop promptly on close
                    if not self.running:
                        break
                    time.sleep(0.1)
        self.state.emit(False, "Disconnected")


class Link(QObject):
    """Owns the worker thread. send() is safe to call from the GUI thread."""
    line = Signal(str)
    state = Signal(bool, str)

    def __init__(self, parent=None):
        super().__init__(parent)
        self._thread: QThread | None = None
        self._worker: _Worker | _HttpWorker | None = None
        self.connected = False

    def open(self, port: str):
        """port: a serial port such as "COM6" or "/dev/ttyACM0", or WIFI_TARGET."""
        self.close()
        self._thread = QThread()
        self._worker = _HttpWorker(port) if is_wifi(port) else _Worker(port)
        self._worker.moveToThread(self._thread)
        self._thread.started.connect(self._worker.run)
        self._worker.line.connect(self.line)
        self._worker.state.connect(self._on_state)
        self._thread.start()

    def _on_state(self, up: bool, msg: str):
        self.connected = up
        self.state.emit(up, msg)

    def close(self):
        # A WiFi request in flight can take up to HTTP_TIMEOUT_S to give up;
        # the thread must have ended before its QThread object goes away.
        wait_ms = int((HTTP_TIMEOUT_S + 1) * 1000) if isinstance(self._worker, _HttpWorker) else 2000
        if self._worker:
            self._worker.running = False
        if self._thread:
            self._thread.quit()
            self._thread.wait(wait_ms)
        self._thread = None
        self._worker = None
        self.connected = False

    def send(self, cmd: str):
        if self._worker:
            self._worker.out.put(cmd)
