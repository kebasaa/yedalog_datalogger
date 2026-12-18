"""The window starts without a logger, explains a silent port, and follows
ports being plugged in. Runs Qt offscreen: no window appears."""
import json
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
    assert win.port_box.count() == 2           # OTHER and the WiFi entry
    assert "No logger found" in win.statusBar().currentMessage()
    assert not win.start_btn.isEnabled()


def test_plugged_in_logger_is_listed_and_selected(win, ports):
    assert win.port_box.currentData() == "COM3"
    ports.append(LOGGER)
    win.last_scan = 0
    win._tick()
    assert win.port_box.count() == 3
    assert win.port_box.currentData() == "COM6"
    assert "Connect" in win.statusBar().currentMessage()


def test_saved_port_is_kept_over_a_logger(win, ports, tmp_path):
    ports[:] = [OTHER, LOGGER]
    win.settings.setValue("port", "COM3")
    win._refresh_ports()
    assert win.port_box.currentData() == "COM3"


def test_wifi_is_offered_last_and_remembered(win, ports):
    ports[:] = [OTHER, LOGGER]
    win._refresh_ports()
    last = win.port_box.count() - 1
    assert win.port_box.itemData(last) == "wifi:192.168.4.1"
    assert "hotspot" in win.port_box.itemText(last)
    win.settings.setValue("port", "wifi:192.168.4.1")
    win._refresh_ports()
    assert win.port_box.currentData() == "wifi:192.168.4.1"


def test_silent_wifi_logger_is_explained(win, monkeypatch):
    win.port_box.setCurrentIndex(win.port_box.findData("wifi:192.168.4.1"))
    win.link = FakeLink(connected=True)
    clock = [1000.0]
    monkeypatch.setattr(ui.time, "time", lambda: clock[0])
    win._ask_info()
    clock[0] += ui.INFO_TIMEOUT_S + 1
    win._check_info_wait()
    msg = win.statusBar().currentMessage()
    assert "WiFi hotspot (192.168.4.1)" in msg and "USB" in msg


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


# --------------------------------------------------------------- diff steps --
def _ready_with_h2o(win):
    win.link = FakeLink(connected=True)
    win.phase, win.clock_ok = "ready", True
    win._on_cal(P.CalSnapshot.from_payload({"open": True, "q": [
        {"name": "h2o", "unit": "mmol/mol", "zu": "mmol/mol", "su": "°C dew point",
         "modes": ["zero", "span", "diff"], "n": 2, "s": [{}, {}]}]}))
    win._on_live(P.Live.from_payload({"open": True, "q": "h2o", "v": []}))


def _step(point, ok, sensor=0, code=0, err=""):
    return P.Step.from_payload({"kind": "diff", "q": "h2o", "s": sensor, "point": point,
                                "meas": 7.5, "ok": ok, "code": code, "err": err})


def test_diff_high_waits_for_a_low_point(win):
    _ready_with_h2o(win)
    assert win.low_btn.isEnabled()
    assert not win.high_btn.isEnabled()
    win._on_step(_step("low", True, 0))
    win._on_step(_step("low", True, 1))
    assert win.high_btn.isEnabled()
    win._on_link_state(True, "Connected to COM6")  # reconnected: the logger may have reset
    win.phase = "ready"
    win._set_enabled()
    assert not win.high_btn.isEnabled()


def test_rejected_step_pops_up_once(win, monkeypatch):
    shown = []
    monkeypatch.setattr(ui.QMessageBox, "warning",
                        staticmethod(lambda parent, title, text, *a: shown.append(text)))
    _ready_with_h2o(win)
    win.pending_step = {"t": time.time(), "label": "diff high"}
    reason = "no low point yet - do the low point first"
    win._on_step(_step("high", False, 0, 5, reason))
    win._on_step(_step("high", False, 1, 5, reason))
    assert len(shown) == 1
    assert "h2o diff high was rejected" in shown[0] and reason in shown[0]


def test_accepted_step_does_not_pop_up(win, monkeypatch):
    shown = []
    monkeypatch.setattr(ui.QMessageBox, "warning",
                        staticmethod(lambda parent, title, text, *a: shown.append(text)))
    _ready_with_h2o(win)
    win.pending_step = {"t": time.time(), "label": "diff low"}
    win._on_step(_step("low", True, 0))
    assert shown == []


def test_calibrated_line_is_drawn_over_raw(win):
    win.plot.set_quantity("h2o", "mmol/mol")
    win.plot.add_live(0, 7.5, 7.5)                # uncalibrated: calibrated == raw
    raw = win.plot._curves[("raw", 0)]
    cal = win.plot._curves[("cal", 0)]
    assert cal.zValue() > raw.zValue()
    assert cal.opts["pen"].width() < raw.opts["pen"].width()
    assert raw.opts["pen"].color().alpha() < 255


# ----------------------------------------------------- every quantity kept --
TWO_QUANTITIES = {"open": False, "q": [
    {"name": "temperature", "unit": "°C", "zu": "°C", "su": "°C",
     "modes": ["zero", "span", "diff"], "n": 2, "s": [{}, {}]},
    {"name": "h2o", "unit": "mmol/mol", "zu": "mmol/mol", "su": "°C dew point",
     "modes": ["zero", "span", "diff"], "n": 2, "s": [{}, {}]}]}


def _live_all(selected, t_val, h_val):
    return P.Live.from_payload({"q": selected, "all": True, "v": [
        {"q": "temperature", "s": 0, "raw": t_val, "cal": t_val, "flag": -1},
        {"q": "temperature", "s": 1, "raw": t_val + 0.2, "cal": t_val + 0.2, "flag": -1},
        {"q": "h2o", "s": 0, "raw": h_val, "cal": h_val, "flag": -1},
        {"q": "h2o", "s": 1, "raw": h_val + 3, "cal": h_val, "flag": 3}]})


def test_switching_quantity_keeps_every_history(win):
    win.link = FakeLink(connected=True)
    win.phase, win.clock_ok = "ready", True
    win._on_cal(P.CalSnapshot.from_payload(TWO_QUANTITIES))
    win.q_box.setCurrentIndex(win.q_box.findData("temperature"))
    for i in range(5):
        win._on_live(_live_all("temperature", 21.0 + i, 7.5))
    assert win.plot.points("temperature", "raw", 0) == 5
    assert win.plot.points("h2o", "raw", 1) == 5          # recorded while not shown

    win.q_box.setCurrentIndex(win.q_box.findData("h2o"))  # switch: nothing is lost
    assert win.plot.quantity == "h2o"
    assert win.plot.points("temperature", "raw", 0) == 5
    shown = win.plot._curves[("cal", 1)]
    assert list(shown.getData()[1]) == [7.5] * 5          # h2o s1 calibrated
    assert "s1: raw 10.5" in win.readout_lbl.text()

    win._on_live(_live_all("h2o", 26.0, 7.6))
    assert win.plot.points("temperature", "raw", 0) == 6
    win.plot.clear_data()                                  # Clear: only the shown quantity
    assert win.plot.points("h2o", "raw", 0) == 0
    assert win.plot.points("temperature", "raw", 0) == 6


def test_live_is_asked_every_two_seconds(win, monkeypatch):
    now = [1000.0]
    monkeypatch.setattr(ui.time, "time", lambda: now[0])
    win.link = FakeLink(connected=True)
    win.phase, win.clock_ok = "ready", True
    sent = []
    for _ in range(10):                   # ten 1-s ticks, slightly early as timers are
        win._tick()
        sent.append(win.link.sent.count(P.CMD_LIVE))
        now[0] += 0.98
    assert sent[-1] == 5
    assert sent[:4] == [1, 1, 2, 2]


def test_older_firmware_still_plots_the_selected_quantity(win):
    win.link = FakeLink(connected=True)
    win.phase, win.clock_ok = "ready", True
    win._on_cal(P.CalSnapshot.from_payload(TWO_QUANTITIES))
    win.q_box.setCurrentIndex(win.q_box.findData("h2o"))
    win._on_live(P.Live.from_payload({"q": "h2o", "v": [{"s": 0, "raw": 7.5, "cal": 7.5}]}))
    assert win.plot.points("h2o", "raw", 0) == 1
    assert win.plot.points("temperature", "raw", 0) == 0


def test_offset_wording():
    assert ui._fmt_offset(7) == "7 s"
    assert ui._fmt_offset(-250) == "4 min 10 s"
    assert ui._fmt_offset(3 * 3600 + 120) == "3 h 2 min"
    assert ui._fmt_offset(86400) == "1 day"
    assert ui._fmt_offset(12 * 86400) == "12 days"


# ------------------------------------------------------------ averaging time --
def _info_avg(avg):
    p = {"dev": "yeda1", "ver": "x", "board": "cosime", "mac": "AA",
         "utc": int(time.time()), "clock": "rtc"}
    if avg is not None:
        p["avg"] = avg
    return P.LoggerInfo.from_payload(p)


def test_averaging_shows_the_loggers_period(win, asked):
    _connect(win)
    win._on_info(_info_avg(30))
    assert win.avg_spin.value() == 30 and win.avg_s == 30
    assert win.avg_spin.isEnabled()
    assert not any(c.startswith("calavg/") for c in win.link.sent)   # showing is not setting


def test_changing_the_averaging_sets_it_on_the_logger(win, asked, monkeypatch):
    monkeypatch.setattr(ui.QTimer, "singleShot", staticmethod(lambda ms, fn: fn()))
    _connect(win)
    win._on_info(_info_avg(10))
    win.avg_spin.setValue(60)
    assert "calavg/60" in win.link.sent
    assert win.link.sent[-1] == P.CMD_INFO        # read back to confirm
    assert win.avg_s == 60
    assert win._step_timeout() >= 60 * 1.05 + 10


def test_older_firmware_cannot_change_the_averaging(win, asked):
    _connect(win)
    win._on_info(_info_avg(None))
    assert not win.avg_spin.isEnabled()
    assert win.avg_s == P.AVG_DEFAULT_S
    assert "10 s" in win.avg_spin.toolTip()


def test_progress_follows_the_period(win, asked):
    _connect(win)
    win._on_info(_info_avg(20))
    win._begin_step("cal/zero/co2/0/0", "zero")
    assert win.progress.maximum() == 20
    win._on_sample(P.Sample.from_payload({"q": "co2", "s": 0, "i": 7, "n": 20, "v": 400.0}))
    assert win.progress.value() == 7
    assert win.progress.text() == "measuring 7 / 20"
    assert not win.avg_spin.isEnabled()           # not while a step is measuring


def test_averaging_command_limits():
    assert P.cmd_avg(10) == "calavg/10"
    for bad in (P.AVG_MIN_S - 1, P.AVG_MAX_S + 1):
        with pytest.raises(ValueError):
            P.cmd_avg(bad)


# ---------------------------------------------------------- saving a session --
def _cal(open_, pending=0):
    return P.CalSnapshot.from_payload({"open": open_, "pending": pending, "q": [
        {"name": "h2o", "unit": "mmol/mol", "zu": "mmol/mol", "su": "°C dew point",
         "modes": ["zero", "span", "diff"], "n": 2, "s": [{}, {}]}]})


@pytest.fixture
def warned(monkeypatch):
    shown = []
    monkeypatch.setattr(ui.QMessageBox, "warning",
                        staticmethod(lambda parent, title, text, *a: shown.append((title, text))))
    return shown


@pytest.fixture
def unsaved(win, tmp_path):
    """Connected, with an open session holding three unsaved values."""
    win.store = ui.Store(tmp_path / "out")
    win.info = _info(int(time.time()))
    win.link = FakeLink(connected=True)
    win.phase, win.clock_ok = "ready", True
    win._on_cal(_cal(True, 3))
    win._on_live(P.Live.from_payload({"open": True, "pending": 3, "q": "h2o", "v": []}))
    win.session_id = "s1"
    return win


def _answer(win, monkeypatch, answer):
    asked = []
    monkeypatch.setattr(win, "_ask_unsaved", lambda n, measuring: asked.append((n, measuring)) or answer)
    return asked


def test_save_counts_only_when_the_session_is_closed(unsaved, warned):
    unsaved.stop_btn.click()
    assert unsaved.link.sent[-2:] == [P.CMD_STOP, P.CMD_CAL]
    assert not unsaved.stop_btn.isEnabled()
    unsaved._on_cal(_cal(True, 3))                  # an answer from before the save
    assert unsaved.saving and not (unsaved.store.folder / "calibrations.csv").exists()
    unsaved._on_cal(_cal(False))
    assert unsaved.saving is None and warned == []
    rows = (unsaved.store.folder / "calibrations.csv").read_text(encoding="utf-8").splitlines()
    assert len(rows) == 3 and ",save," in rows[1] and ",s1," in rows[1]
    unsaved._on_live(P.Live.from_payload({"open": False, "q": "h2o", "v": []}))
    assert "Saved on the logger at" in unsaved.session_lbl.text()


def test_unconfirmed_save_is_reported(unsaved, warned, monkeypatch):
    now = [1000.0]
    monkeypatch.setattr(ui.time, "time", lambda: now[0])
    unsaved._save_session()
    now[0] += ui.SAVE_RESEND_S + 1
    unsaved._check_save()
    assert unsaved.link.sent[-1] == P.CMD_CAL and warned == []
    unsaved._on_cal(_cal(True, 3))                  # the logger could not write
    now[0] += ui.SAVE_TIMEOUT_S
    unsaved._check_save()
    assert [t for t, _ in warned] == ["Not saved"]
    assert unsaved.saving is None and unsaved.stop_btn.isEnabled()
    assert not (unsaved.store.folder / "calibrations.csv").exists()


def test_losing_the_link_while_saving_is_reported(unsaved, warned):
    unsaved._save_session()
    unsaved.link.connected = False
    unsaved._on_link_state(False, "Lost COM6")
    assert [t for t, _ in warned] == ["Not saved"]


def test_closing_asks_about_unsaved_values(unsaved, monkeypatch):
    asked = _answer(unsaved, monkeypatch, "cancel")
    assert not unsaved.close()
    assert asked == [(3, False)] and unsaved.link.connected
    _answer(unsaved, monkeypatch, "leave")
    assert unsaved.close()
    assert P.CMD_STOP not in unsaved.link.sent and not unsaved.link.connected


def test_closing_waits_for_the_save(unsaved, monkeypatch):
    _answer(unsaved, monkeypatch, "save")
    assert not unsaved.close()                      # sent, not confirmed yet
    assert P.CMD_STOP in unsaved.link.sent and unsaved.link.connected
    assert not unsaved.close()                      # closing again does not skip the wait
    unsaved._on_cal(_cal(False))
    assert not unsaved.link.connected


def test_failed_save_keeps_the_window_open(unsaved, warned, monkeypatch):
    now = [1000.0]
    monkeypatch.setattr(ui.time, "time", lambda: now[0])
    _answer(unsaved, monkeypatch, "save")
    unsaved.close()
    now[0] += ui.SAVE_TIMEOUT_S + 1
    unsaved._check_save()
    assert warned and unsaved.link.connected


def test_disconnect_asks_too(unsaved, monkeypatch):
    asked = _answer(unsaved, monkeypatch, "cancel")
    unsaved._toggle_connect()
    assert asked and unsaved.link.connected
    _answer(unsaved, monkeypatch, "save")
    unsaved._toggle_connect()
    unsaved._on_cal(_cal(False))
    assert not unsaved.link.connected and unsaved.connect_btn.text() == "Connect"


def test_nothing_unsaved_closes_without_asking(unsaved, monkeypatch):
    asked = _answer(unsaved, monkeypatch, "cancel")
    unsaved._on_cal(_cal(False))
    unsaved._on_live(P.Live.from_payload({"open": False, "q": "h2o", "v": []}))
    assert unsaved.close() and asked == []


def test_locked_csv_does_not_hide_the_save(unsaved, warned, monkeypatch):
    def locked(*a, **k):
        raise PermissionError(13, "Permission denied")
    monkeypatch.setattr(unsaved.store, "write_snapshot", locked)
    unsaved._save_session()
    unsaved._on_cal(_cal(False))
    assert unsaved.saving is None
    assert warned[0][0] == "File not written" and "The logger has saved" in warned[0][1]


def test_locked_step_log_does_not_lose_the_result(unsaved, warned, monkeypatch):
    def locked(*a, **k):
        raise PermissionError(13, "Permission denied")
    monkeypatch.setattr(unsaved.store, "write_step", locked)
    unsaved.pending_step = {"t": time.time(), "label": "diff low"}
    unsaved._on_step(_step("low", True, 0))
    assert unsaved.pending_step is None and "h2o" in unsaved.diff_low_time
    assert [t for t, _ in warned] == ["File not written"]


# ------------------------------------------------------- building on old points --
def _ready_with_stored(win, name="h2o", **points):
    _ready_with_h2o(win)
    win._on_cal(P.CalSnapshot.from_payload({"open": True, "q": [
        {"name": name, "unit": "x", "zu": "x", "su": "x",
         "modes": ["zero", "span", "diff"], "n": 2, "s": [dict(points), dict(points)]}]}))
    win._set_enabled()
    win.span_ref.setText("20")
    win.link.sent.clear()


def _steps(win):
    return [c for c in win.link.sent if c.startswith("cal/")]


def test_span_on_a_stored_zero_is_asked_about(win, asked):
    _ready_with_stored(win, ref_zero=0.0, sen_zero=0.87)
    win._do_span()
    assert "age is not known" in asked["texts"][0] and _steps(win) == []
    asked["answer"] = ui.QMessageBox.Yes
    win._do_span()
    assert len(_steps(win)) == 1


def test_span_right_after_the_zero_is_not_asked_about(win, asked, monkeypatch):
    _ready_with_stored(win, ref_zero=0.0, sen_zero=0.87)
    now = [1000.0]
    monkeypatch.setattr(ui.time, "time", lambda: now[0])
    win.zero_time[("h2o", 0)] = now[0]
    now[0] += 60
    win._do_span()
    assert asked["texts"] == [] and len(_steps(win)) == 1
    win.pending_step = None
    now[0] += 3 * 3600
    win._do_span()
    assert "is 3 h 1 min old" in asked["texts"][0] and len(_steps(win)) == 1


def test_temperature_is_never_asked_about(win, asked):
    _ready_with_stored(win, name="temperature", ref_zero=0.0, sen_zero=0.1)
    win._do_span()
    assert asked["texts"] == [] and len(_steps(win)) == 1


def test_diff_high_works_on_a_stored_low_point(win, asked):
    _ready_with_stored(win, ref_diff=7.5)
    assert win.high_btn.isEnabled()
    win._update_hints()
    assert "uses the low point stored earlier" in win.hint_lbl.text()
    win._do_diff("high")
    assert "low point" in asked["texts"][0] and _steps(win) == []
    asked["answer"] = ui.QMessageBox.Yes
    win._do_diff("high")
    assert len(_steps(win)) == 1


# ------------------------------------------------------- clearing stored points --
H2O_AS_STORED = {"open": True, "q": [
    {"name": "h2o", "unit": "mmol/mol", "zu": "mmol/mol", "su": "°C dew point",
     "modes": ["zero", "span", "diff"], "n": 2, "s": [
         {"flag": 2, "ref_zero": 0.0, "sen_zero": 0.87, "ref_span": 24.0, "sen_span": 20.0,
          "ref_diff": 7.5},
         {"flag": 5, "ref_zero": 0.0, "sen_zero": 0.0, "ref_diff": 10.5}]}]}


@pytest.fixture
def stored(win):
    _ready_with_h2o(win)
    win.info = P.LoggerInfo.from_payload({"dev": "yeda1", "mac": "AA", "flags": 2})
    win._on_cal(P.CalSnapshot.from_payload(H2O_AS_STORED))
    win._set_enabled()
    win.link.sent.clear()
    return win


def _clear(win, *keys):
    d = ui.ClearPointsDialog(win._q(), win)
    for k in keys:
        d.boxes[k].setChecked(True)
    win._start_clearing(win._q(), d.chosen(), d.names())
    return d


def _ack(win, ok=True):
    name = win.link.sent[-1].split("/")[1]
    win._on_put({"name": name, "ok": ok})


def test_clear_dialog_offers_only_stored_points(stored):
    d = ui.ClearPointsDialog(stored._q(), stored)
    assert {k for k, b in d.boxes.items() if b.isEnabled()} == {
        ("zero", 0), ("span", 0), ("zero", 1), ("diff", None)}
    assert not d.clear_btn.isEnabled()
    d.boxes[("zero", 1)].setChecked(True)
    assert d.clear_btn.isEnabled()
    assert d.names() == ["ref_h2o_1_zero", "sen_h2o_1_zero"]


def test_clearing_the_differential_takes_both_sensors_one_by_one(stored):
    stored.diff_low_time["h2o"] = time.time()
    _clear(stored, ("diff", None))
    assert stored.link.sent == ["calput/ref_h2o_0_diff/nan"]      # waits for the answer
    assert not stored.stop_btn.isEnabled() and not stored.clear_btn.isEnabled()
    _ack(stored)
    assert stored.link.sent[-1] == "calput/ref_h2o_1_diff/nan"
    _ack(stored)
    assert stored.link.sent[-1] == P.CMD_CAL and stored.clearing is None
    assert "h2o" not in stored.diff_low_time
    assert stored.stop_btn.isEnabled()
    assert P.CMD_STOP not in stored.link.sent                     # saving is the user's step


def test_unanswered_clearing_is_reported(stored, warned, monkeypatch):
    now = [1000.0]
    monkeypatch.setattr(ui.time, "time", lambda: now[0])
    _clear(stored, ("zero", 1))
    now[0] += ui.PUT_TIMEOUT_S + 1
    stored._tick()
    assert [t for t, _ in warned] == ["Not cleared"] and stored.clearing is None


def test_clearing_needs_an_open_session(stored):
    stored._on_live(P.Live.from_payload({"open": False, "q": "h2o", "v": []}))
    assert not stored.clear_btn.isEnabled()
    _clear(stored, ("diff", None))
    assert stored.link.sent == []


def test_following_sensor_is_explained(stored):
    stored._update_hints()
    assert "Sensor 1 follows sensor 0" in stored.hint_lbl.text()
    assert "Sensor 0 follows" not in stored.hint_lbl.text()


# ------------------------------------------------------------- dates of points --
def _with_dates(stored, t_zero=None, t_low=None, flags=(2, 5)):
    p = json.loads(json.dumps(H2O_AS_STORED))
    p["q"][0].update(t_low=t_low, t_high=None)
    for s, f in zip(p["q"][0]["s"], flags):
        s.update(t_zero=t_zero, t_span=None, flag=f)
    stored._on_cal(P.CalSnapshot.from_payload(p))
    stored.span_ref.setText("20")
    stored.link.sent.clear()


def test_a_dated_zero_is_asked_about_by_its_age(stored, asked):
    _with_dates(stored, t_zero=int(time.time()) - 600)
    stored._update_hints()
    assert "zero done 10 min" in stored.hint_lbl.text()
    stored._do_span()                                  # 10 min old, from before connecting
    assert asked["texts"] == [] and len(_steps(stored)) == 1
    stored.pending_step = None
    _with_dates(stored, t_zero=int(time.time()) - 3 * 86400 - 60)
    stored._do_span()
    assert "is 3 days old" in asked["texts"][0] and _steps(stored) == []


def test_dates_are_shown(stored):
    t = 1797590820
    _with_dates(stored, t_zero=t)
    assert stored.table.horizontalHeaderItem(12).text() == "Zero done"
    assert stored.table.item(0, 12).text() == ui._fmt_date(t) and stored.table.item(0, 14).text() == ""
    d = ui.ClearPointsDialog(stored._q(), stored)
    assert ui._fmt_date(t) in d.boxes[("zero", 0)].text()
    assert "no date" in d.boxes[("diff", None)].text()


def test_unused_differential_is_explained(stored):
    _with_dates(stored, flags=(2, 2))
    stored._update_hints()
    assert "The differential is not used" in stored.hint_lbl.text()
