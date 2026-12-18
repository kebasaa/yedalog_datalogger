"""The WiFi connection, against a stand-in logger served on this PC.

The stand-in answers /rest/<command> and /api/at/<n> the way the firmware does
(src/dl_api.h), so the app's side is tested without a logger or a hotspot."""
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import pytest
from PySide6.QtCore import Qt

import link as L

# The worker emits from its own thread; without an event loop running here, a
# queued signal would never arrive, so the tests connect directly.
D = Qt.DirectConnection


def test_parse_at_reply():
    nxt, first, more, lines = L.parse_at_reply(
        'next 43 first 7 more 1\n41 @live {"open":false}\n42 Calibration steps now average 20 s\n')
    assert (nxt, first, more) == (43, 7, True)
    assert lines == [(41, '@live {"open":false}'), (42, "Calibration steps now average 20 s")]
    assert L.parse_at_reply("next 1 first 1 more 0\n") == (1, 1, False, [])
    with pytest.raises(ValueError):
        L.parse_at_reply("<html>captive portal</html>")


def test_rest_path():
    assert L.rest_path("cal/zero/co2/1/0.54") == "/rest/cal/zero/co2/1/0.54"
    assert L.rest_path("calput/sen_h2o_1_diff/-2.5") == "/rest/calput/sen_h2o_1_diff/-2.5"
    assert L.rest_path(" calinfo \n") == "/rest/calinfo"
    assert L.rest_path("a b") == "/rest/a%20b"


def test_targets():
    assert L.is_wifi(L.WIFI_TARGET) and not L.is_wifi("COM6") and not L.is_wifi("")
    assert L.describe(L.WIFI_TARGET) == "the WiFi hotspot (192.168.4.1)"
    assert L.describe("COM6") == "COM6"


class FakeLogger:
    """Keeps a numbered log like DlAtLog and answers like the firmware."""

    def __init__(self, keep=50, per_reply=3):
        self.lines = []          # (n, text)
        self.next = 1
        self.keep = keep
        self.per_reply = per_reply
        self.commands = []
        self.lock = threading.Lock()

    def add(self, text):
        with self.lock:
            self.lines.append((self.next, text))
            self.next += 1
            self.lines = self.lines[-self.keep:]

    def restart(self):
        with self.lock:
            self.lines, self.next = [], 1

    def at(self, frm):
        with self.lock:
            first = self.lines[0][0] if self.lines else self.next
            if frm >= self.next:
                return f"next {self.next} first {first} more 0\n"
            rows = [(n, t) for n, t in self.lines if n >= frm][: self.per_reply]
            upto = rows[-1][0] + 1 if rows else self.next
            body = "".join(f"{n} {t}\n" for n, t in rows)
            return f"next {upto} first {first} more {int(upto < self.next)}\n" + body


@pytest.fixture
def logger():
    fake = FakeLogger()

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def do_GET(self):
            if self.path.startswith("/rest/"):
                cmd = self.path[len("/rest/"):]
                fake.commands.append(cmd)
                if cmd == "calinfo":
                    fake.add('@info {"fw":"test"}')
                body = b'{"ok":true,"lines":[]}'
                ctype = "application/json"
            elif self.path.startswith("/api/at/"):
                body = fake.at(int(self.path.rsplit("/", 1)[1])).encode()
                ctype = "text/plain"
            else:
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    srv = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    fake.target = f"wifi:127.0.0.1:{srv.server_address[1]}"
    yield fake
    srv.shutdown()
    srv.server_close()


@pytest.fixture
def worker(logger, monkeypatch):
    monkeypatch.setattr(L, "WIFI_POLL_S", 0.05)
    w = L._HttpWorker(logger.target)
    got = {"lines": [], "states": []}
    w.line.connect(got["lines"].append, D)
    w.state.connect(lambda up, msg: got["states"].append((up, msg)), D)
    t = threading.Thread(target=w.run, daemon=True)
    w.got = got
    yield w, t
    w.running = False
    t.join(5)


def wait_for(cond, timeout=5.0):
    end = time.time() + timeout
    while time.time() < end:
        if cond():
            return True
        time.sleep(0.02)
    return False


def test_old_lines_are_not_replayed_and_new_ones_arrive_in_order(logger, worker):
    w, t = worker
    logger.add("@live {\"old\":true}")
    t.start()
    assert wait_for(lambda: w.got["states"] and w.got["states"][0][0])
    for k in range(8):                       # more than one reply's worth
        logger.add(f"line {k}")
    assert wait_for(lambda: len(w.got["lines"]) >= 8)
    assert w.got["lines"] == [f"line {k}" for k in range(8)]


def test_commands_go_to_rest_and_their_answer_comes_back(logger, worker):
    w, t = worker
    t.start()
    assert wait_for(lambda: w.got["states"])
    w.out.put("calinfo")
    assert wait_for(lambda: '@info {"fw":"test"}' in w.got["lines"])
    assert logger.commands == ["calinfo"]


def test_a_restarted_logger_is_followed(logger, worker):
    w, t = worker
    for k in range(5):
        logger.add(f"before {k}")
    t.start()
    assert wait_for(lambda: w.got["states"])
    logger.restart()
    logger.add("booted")
    assert wait_for(lambda: "booted" in w.got["lines"])
    assert "# The logger has restarted" in w.got["lines"]


def test_missed_lines_are_reported(logger, worker, monkeypatch):
    w, t = worker
    logger.keep = 3
    t.start()
    assert wait_for(lambda: w.got["states"])
    w.running = False                         # stop polling while lines pile up
    t.join(5)
    for k in range(10):
        logger.add(f"x {k}")
    w.running = True
    t2 = threading.Thread(target=w._poll, daemon=True)
    t2.start()
    t2.join(5)
    assert any("missed" in s for s in w.got["lines"])
    assert w.got["lines"][-3:] == ["x 7", "x 8", "x 9"]


def test_no_logger_is_said_once(monkeypatch):
    monkeypatch.setattr(L, "HTTP_TIMEOUT_S", 0.3)
    w = L._HttpWorker("wifi:127.0.0.1:9")       # nothing listens there
    states = []
    w.state.connect(lambda up, msg: states.append((up, msg)), D)
    t = threading.Thread(target=w.run, daemon=True)
    t.start()
    time.sleep(2.6)                              # one retry cycle and a bit
    w.running = False
    t.join(5)
    told = [m for up, m in states if "No logger answers" in m]
    assert len(told) == 1 and "hotspot" in told[0]
