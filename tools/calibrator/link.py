"""Serial connection to the logger, on its own thread.

Opened with DTR and RTS held low. Asserting either on open resets the board (the
ESP32-S3's USB-Serial-JTAG treats them as a reset request, and the ESP8266
boards wire them to EN and GPIO0), which would end any calibration session in
progress and throw away its unsaved values.
"""
from __future__ import annotations

import queue
import time

import serial
import serial.tools.list_ports
from PySide6.QtCore import QObject, QThread, Signal

BAUD = 115200

# Espressif native USB first (the COSIME ESP32-S3), then common USB-serial
# bridges found on ESP8266 boards.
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
        while self.running:
            if ser is None:
                try:
                    ser = self._open()
                    buf = b""
                    was_up = True
                    self.state.emit(True, f"Connected to {self.port}")
                except (serial.SerialException, OSError) as e:
                    if was_up:
                        self.state.emit(False, f"Lost {self.port}, retrying: {e}")
                        was_up = False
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
                was_up = False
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


class Link(QObject):
    """Owns the worker thread. send() is safe to call from the GUI thread."""
    line = Signal(str)
    state = Signal(bool, str)

    def __init__(self, parent=None):
        super().__init__(parent)
        self._thread: QThread | None = None
        self._worker: _Worker | None = None
        self.connected = False

    def open(self, port: str):
        self.close()
        self._thread = QThread()
        self._worker = _Worker(port)
        self._worker.moveToThread(self._thread)
        self._thread.started.connect(self._worker.run)
        self._worker.line.connect(self.line)
        self._worker.state.connect(self._on_state)
        self._thread.start()

    def _on_state(self, up: bool, msg: str):
        self.connected = up
        self.state.emit(up, msg)

    def close(self):
        if self._worker:
            self._worker.running = False
        if self._thread:
            self._thread.quit()
            self._thread.wait(2000)
        self._thread = None
        self._worker = None
        self.connected = False

    def send(self, cmd: str):
        if self._worker:
            self._worker.out.put(cmd)
