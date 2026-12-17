"""The window starts without a logger, explains a silent port, and follows
ports being plugged in. Runs Qt offscreen: no window appears."""
import os
import time

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")

import pytest  # noqa: E402
from PySide6.QtCore import QSettings  # noqa: E402
from PySide6.QtWidgets import QApplication  # noqa: E402

import protocol as P  # noqa: E402
import ui  # noqa: E402

OTHER = ("COM3", "Intel(R) Active Management Technology - SOL (COM3)", False)
LOGGER = ("COM6", "USB JTAG/serial debug unit (COM6)", True)


@pytest.fixture(scope="module")
def app():
    return QApplication.instance() or QApplication([])


class FakeLink:
    """Stands in for link.Link: records commands, never touches a port."""

    def __init__(self, connected=False):
        self.connected = connected
        self._worker = object() if connected else None
        self.sent = []

    def send(self, cmd):
        self.sent.append(cmd)

    def close(self):
        self._worker = None
        self.connected = False


@pytest.fixture
def ports(monkeypatch):
    current = [OTHER]
    monkeypatch.setattr(ui, "list_ports", lambda: list(current))
    return current


@pytest.fixture
def win(app, ports, tmp_path):
    w = ui.MainWindow(QSettings(str(tmp_path / "test.ini"), QSettings.IniFormat))
    w.timer.stop()
    w.link.close()
    yield w
    w.link = FakeLink()
    w.close()


def test_starts_without_a_logger(win):
    win._tick()
    assert win.windowTitle() == "Yeda calibrator"
    assert win.port_box.count() == 1
    assert "No logger found" in win.statusBar().currentMessage()
    assert not win.start_btn.isEnabled()


def test_plugged_in_logger_is_listed_and_selected(win, ports):
    assert win.port_box.currentData() == "COM3"
    ports.append(LOGGER)
    win.last_scan = 0
    win._tick()
    assert win.port_box.count() == 2
    assert win.port_box.currentData() == "COM6"
    assert "Connect" in win.statusBar().currentMessage()


def test_saved_port_is_kept_over_a_logger(win, ports, tmp_path):
    ports[:] = [OTHER, LOGGER]
    win.settings.setValue("port", "COM3")
    win._refresh_ports()
    assert win.port_box.currentData() == "COM3"


def test_silent_port_gets_one_resend_then_an_explanation(win, monkeypatch):
    win.link = FakeLink(connected=True)
    now = [1000.0]
    monkeypatch.setattr(ui.time, "time", lambda: now[0])
    win._on_link_state(True, "Connected to COM3")
    assert win.link.sent == [P.CMD_INFO]

    now[0] += ui.INFO_RESEND_S + 0.5
    win._tick()
    assert win.link.sent == [P.CMD_INFO, P.CMD_INFO]

    now[0] += ui.INFO_TIMEOUT_S
    win._tick()
    msg = win.statusBar().currentMessage()
    assert "No answer from a logger on" in msg
    assert ui.MIN_FIRMWARE in msg
    assert win.info_wait is None
    assert win.phase == "info1"          # a late @info still carries on

    sent = len(win.link.sent)
    now[0] += 60
    win._tick()
    assert win.link.sent[sent:].count(P.CMD_INFO) == 0   # no more asking


def test_info_answer_stops_the_wait(win, monkeypatch):
    win.link = FakeLink(connected=True)
    win._on_link_state(True, "Connected to COM6")
    assert win.info_wait is not None
    win.phase = "info2"                  # as after settime, with the clock now right
    win._on_info(P.LoggerInfo.from_payload(
        {"dev": "yeda1", "ver": "x", "board": "cosime", "mac": "AA",
         "utc": int(time.time()), "clock": "pc"}))
    assert win.info_wait is None
    assert win.clock_ok and win.phase == "ready"
    assert win.link.sent[-1] == P.CMD_CAL


# ------------------------------------------------------------- logger time --
def _info(utc):
    return P.LoggerInfo.from_payload({"dev": "yeda1", "ver": "x", "board": "cosime",
                                      "mac": "AA", "utc": utc, "clock": "rtc"})


@pytest.fixture
def asked(monkeypatch):
    """Answers the 'Set the logger's time?' question; records what was asked."""
    calls = {"answer": ui.QMessageBox.No, "texts": []}

    def question(parent, title, text, *args):
        calls["texts"].append(text)
        return calls["answer"]

    monkeypatch.setattr(ui.QMessageBox, "question", staticmethod(question))
    return calls


def _connect(win):
    win.link = FakeLink(connected=True)
    win._on_link_state(True, "Connected to COM6")


def test_set_time_button(win):
    assert win.clock_btn.text() == "Set logger time"
    assert not win.clock_btn.isEnabled()          # nothing connected


def test_right_clock_is_not_asked_about(win, asked):
    _connect(win)
    win._on_info(_info(int(time.time()) + 1))
    assert asked["texts"] == []
    assert win.clock_ok and win.phase == "ready"
    assert win.link.sent[-1] == P.CMD_CAL
    assert not any(c.startswith("settime/") for c in win.link.sent)


def test_wrong_clock_declined_blocks_only_calibration(win, asked):
    _connect(win)
    win._on_info(_info(int(time.time()) - 3600))
    assert len(asked["texts"]) == 1
    assert "1 h 0 min behind this PC" in asked["texts"][0]
    assert win.phase == "ready" and not win.clock_ok
    assert win.link.sent[-1] == P.CMD_CAL         # quantities still load
    assert not win.start_btn.isEnabled()
    assert win.backup_btn.isEnabled() and win.export_btn.isEnabled()
    assert win.clock_btn.isEnabled()
    assert "Set logger time" in win.statusBar().currentMessage()


def test_wrong_clock_accepted_sets_it(win, asked):
    asked["answer"] = ui.QMessageBox.Yes
    _connect(win)
    win._on_info(_info(int(time.time()) + 600))
    assert "10 min 0 s ahead of this PC" in asked["texts"][0]
    assert win.phase == "settime"
    assert not win.clock_btn.isEnabled()
    win._send_settime()
    assert win.link.sent[-1].startswith("settime/")
    assert win.phase == "info2"


def test_no_clock_is_asked_about_once(win, monkeypatch):
    texts = []

    def question(parent, title, text, *args):
        texts.append(text)
        win._on_info(_info(None))                 # a duplicate @info while the dialog is open
        return ui.QMessageBox.No

    monkeypatch.setattr(ui.QMessageBox, "question", staticmethod(question))
    _connect(win)
    win._on_info(_info(None))
    assert len(texts) == 1
    assert "has no valid time" in texts[0]
    assert win.phase == "ready" and not win.clock_ok


def test_offset_wording():
    assert ui._fmt_offset(7) == "7 s"
    assert ui._fmt_offset(-250) == "4 min 10 s"
    assert ui._fmt_offset(3 * 3600 + 120) == "3 h 2 min"
    assert ui._fmt_offset(86400) == "1 day"
    assert ui._fmt_offset(12 * 86400) == "12 days"
