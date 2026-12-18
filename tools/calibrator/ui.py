"""Main window of the datalogger calibrator."""
from __future__ import annotations

import time
from dataclasses import replace
from datetime import datetime, timezone
from pathlib import Path
from typing import Optional

from PySide6.QtCore import QSettings, Qt, QTimer, QUrl
from PySide6.QtCore import QLocale
from PySide6.QtGui import QDesktopServices, QDoubleValidator, QFont
from PySide6.QtWidgets import (
    QCheckBox, QComboBox, QDialog, QDialogButtonBox, QFileDialog, QFormLayout,
    QGridLayout, QGroupBox, QHBoxLayout, QHeaderView, QLabel, QLineEdit,
    QMainWindow, QMessageBox, QPlainTextEdit, QProgressBar, QPushButton,
    QScrollArea, QSpinBox, QSplitter, QTableWidget, QTableWidgetItem, QTabWidget,
    QVBoxLayout, QWidget,
)

import backup as B
import protocol as P
from link import HOTSPOT_IP, WIFI_TARGET, Link, describe, is_wifi, list_ports

WIFI_TIP = ("For a logger with an ESP32-S3, with this PC on the logger's WiFi hotspot: "
            "press the logger's WiFi button, then join its network from this computer. "
            "Everything works as over USB, a little slower.")
from plot import LivePlot
from store import Store, iso

POLL_MS = 1000               # the window's own tick: plot, timeouts, port scan
LIVE_EVERY_S = 2.0           # calstat/all reads every sensor (~0.3 s busy on the logger)
STEP_TIMEOUT_S = 25          # a step takes ~11 s; give up waiting after this
CLOCK_TOLERANCE_S = 2
MESSAGE_WINDOW_S = 3.0       # plain console lines this soon after a command go to the status bar
SAVE_RESEND_S = 4.0          # no confirmation of a save yet: ask for the state once more
SAVE_TIMEOUT_S = 12.0        # then say it is not saved (over WiFi one request can take 4 s)
PUT_TIMEOUT_S = 5.0          # a restore gives up if one value is not acknowledged in this time
INFO_RESEND_S = 2.0          # ask calinfo again once: USB CDC can drop the first line after enumerating
INFO_TIMEOUT_S = 6.0         # then explain why nothing happens
PORT_SCAN_S = 2.0            # while not connected, look for newly plugged-in ports this often
MIN_FIRMWARE = "6350be8"     # first firmware with calinfo / caljson / calstat


def default_folder() -> Path:
    return Path.home() / "Documents" / "datalogger-calibration"


def _num_edit(text: str = "") -> QLineEdit:
    e = QLineEdit(text)
    v = QDoubleValidator()
    v.setLocale(QLocale.c())             # always a decimal point, whatever the PC's locale
    v.setNotation(QDoubleValidator.StandardNotation)
    e.setValidator(v)
    e.setMaximumWidth(120)
    return e


def _parse(e: QLineEdit) -> Optional[float]:
    t = e.text().strip().replace(",", ".")
    try:
        return float(t)
    except ValueError:
        return None


def _fmt(v, digits: int = 6) -> str:
    return "" if v is None else f"{v:.{digits}g}"


def _fmt_offset(seconds: int) -> str:
    """A clock offset for people: 7 s, 4 min 10 s, 3 h 2 min, 12 days."""
    s = abs(int(seconds))
    if s < 60:
        return f"{s} s"
    if s < 3600:
        return f"{s // 60} min {s % 60} s"
    if s < 86400:
        return f"{s // 3600} h {s % 3600 // 60} min"
    days = s // 86400
    return f"{days} day{'s' if days != 1 else ''}"


def _fmt_date(epoch: Optional[int]) -> str:
    """A point's date in this PC's local time, to the minute (all the logger keeps)."""
    return "" if not epoch else f"{datetime.fromtimestamp(epoch):%Y-%m-%d %H:%M}"


class ManualEntryDialog(QDialog):
    """Certificate values: a reference and what the sensor read at it (the set command)."""

    def __init__(self, q: P.Quantity, sensor: int, parent=None):
        super().__init__(parent)
        self.setWindowTitle(f"Enter {q.name} values by hand")
        form = QFormLayout(self)
        self.kind = QComboBox()
        self.kind.addItem("zero", "zero")
        if q.has_span:
            self.kind.addItem("span", "span")
        self.sensor = QSpinBox()
        self.sensor.setRange(0, max(0, q.count - 1))
        self.sensor.setValue(sensor)
        self.ref = _num_edit()
        self.meas = _num_edit()
        form.addRow("Point", self.kind)
        form.addRow("Sensor", self.sensor)
        form.addRow(f"Reference ({q.unit})", self.ref)
        form.addRow(f"Sensor read ({q.unit})", self.meas)
        note = QLabel("Both values in the sensor's own unit. Needs an open session; "
                      "no timing rules apply.")
        note.setWordWrap(True)
        form.addRow(note)
        buttons = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel)
        buttons.accepted.connect(self.accept)
        buttons.rejected.connect(self.reject)
        form.addRow(buttons)

    def values(self):
        return self.kind.currentData(), self.sensor.value(), _parse(self.ref), _parse(self.meas)


class ClearPointsDialog(QDialog):
    """Which stored points of one quantity to clear. Only stored ones can be ticked."""

    def __init__(self, q: P.Quantity, parent=None):
        super().__init__(parent)
        self.q = q
        self.setWindowTitle(f"Clear stored {q.name} points")
        lay = QVBoxLayout(self)
        self.boxes: dict[tuple, QCheckBox] = {}          # ("zero", sensor) ... ("diff", None)
        for s in q.sensors:
            for kind in ("zero", "span"):
                if kind == "zero" or q.has_span:
                    ref, read = s.points.get(f"ref_{kind}"), s.points.get(f"sen_{kind}")
                    self._add((kind, s.sensor), f"Sensor {s.sensor} {kind}",
                              f"reference {_fmt(ref)}, sensor read {_fmt(read)} {q.unit}"
                              + self._date(s.times.get(kind)),
                              ref is not None or read is not None)
        if q.has_diff:
            # One measurement of both sensors, so never cleared for one of them only
            def pair(key):
                return " / ".join(_fmt(s.points.get(key)) or "–" for s in q.sensors)
            self._add(("diff", None), "Differential, both sensors",
                      f"low {pair('ref_diff')}, high {pair('sen_diff')} {q.unit}"
                      + self._date(max(q.t_low or 0, q.t_high or 0)),
                      any(s.points.get(k) is not None for s in q.sensors
                          for k in ("ref_diff", "sen_diff")))
        for b in self.boxes.values():
            lay.addWidget(b)
        note = QLabel(
            ("A sensor follows the other one through the differential points if it has no own "
             "zero and span, or if the differential is newer. Calibrating one then changes "
             "both. Clear the differential to make them independent.\n\n" if q.has_diff else "")
            + "A sensor with no points left shows its raw value. Nothing is final until "
              "Save & close; Discard brings the stored points back.")
        note.setWordWrap(True)
        lay.addWidget(note)
        buttons = QDialogButtonBox(QDialogButtonBox.Cancel)
        self.clear_btn = buttons.addButton("Clear", QDialogButtonBox.AcceptRole)
        buttons.accepted.connect(self.accept)
        buttons.rejected.connect(self.reject)
        lay.addWidget(buttons)
        self._changed()

    def _date(self, epoch: Optional[int]) -> str:
        return f" ({_fmt_date(epoch) or 'no date'})" if self.q.dated else ""

    def _add(self, key: tuple, title: str, values: str, stored: bool):
        box = QCheckBox(f"{title}: {values}" if stored else f"{title}: nothing stored")
        box.setEnabled(stored)
        box.toggled.connect(self._changed)
        self.boxes[key] = box

    def _changed(self):
        self.clear_btn.setEnabled(bool(self.chosen()))

    def chosen(self) -> list[tuple]:
        return [k for k, b in self.boxes.items() if b.isChecked()]

    def names(self) -> list[str]:
        """The stored names of the ticked points, as calput takes them."""
        return [f"{part}_{self.q.name}_{s.sensor}_{kind}"
                for kind, sensor in self.chosen() for s in self.q.sensors
                if sensor in (None, s.sensor) for part in ("ref", "sen")
                if s.points.get(f"{part}_{kind}") is not None]


class MainWindow(QMainWindow):
    AVG_TIP = ("How long each calibration step measures and averages, one reading a second. "
               "Stored on the logger, so it also applies to steps started from its web page "
               "or console. Longer smooths out noise; the gas must stay stable throughout.")

    def __init__(self, settings: QSettings):
        super().__init__()
        self.settings = settings
        self.setWindowTitle("Yeda calibrator")
        self.resize(1300, 820)

        self.link = Link(self)
        self.link.line.connect(self._on_line)
        self.link.state.connect(self._on_link_state)

        self.store = Store(Path(settings.value("folder", str(default_folder()))))

        # What the logger last told us
        self.info: Optional[P.LoggerInfo] = None
        self.snap: Optional[P.CalSnapshot] = None
        self.live: Optional[P.Live] = None
        # Connection / clock handshake: "" -> "info1" -> ("ask" -> "settime" -> "info2") -> "ready"
        self.phase = ""
        self.clock_ok = False
        self.clock_offset: Optional[int] = None
        # Waiting for @info: when calinfo was sent, whether it was re-sent
        self.info_wait: Optional[float] = None
        self.info_resent = False
        # Serial ports seen at the last scan, and when it ran
        self.port_devs: tuple = ()
        self.last_scan = 0.0
        self.last_live = 0.0               # when calstat/all was last sent
        self.avg_s = P.AVG_DEFAULT_S       # seconds a step averages, as the logger reports it
        self.avg_supported = False         # its firmware has calavg
        # Session and step bookkeeping
        self.session_id = ""
        self.snapshot_event = ""           # "save" | "export" when the next @cal is to be written
        self.pending_step: Optional[dict] = None
        # A save the logger has not confirmed yet: when it was sent, whether the
        # state was asked for again, and what follows ("close", "disconnect", "")
        self.saving: Optional[dict] = None
        self.saved_note = ""               # "Saved on the logger at 14:03."
        self.zero_time: dict[tuple, float] = {}
        self.diff_low_time: dict[str, float] = {}
        self.message_until = 0.0
        # Backup and restore
        self.backup_pending = False        # write a backup file from the next @cal
        self.restore: Optional[dict] = None
        # Points being cleared one value at a time: names to go, the one sent, when
        self.clearing: Optional[dict] = None

        self._build()
        self._refresh_ports()
        self._set_enabled()

        self.timer = QTimer(self)
        self.timer.timeout.connect(self._tick)
        self.timer.start(POLL_MS)

    # ============================================================== layout ==
    def _build(self):
        central = QWidget()
        root = QVBoxLayout(central)

        # --- connection bar
        bar = QHBoxLayout()
        self.port_box = QComboBox()
        self.port_box.setMinimumWidth(260)
        refresh = QPushButton("↻")
        refresh.setToolTip("Look for serial ports again")
        refresh.clicked.connect(lambda: self._refresh_ports())
        self.connect_btn = QPushButton("Connect")
        self.connect_btn.clicked.connect(self._toggle_connect)
        self.clock_btn = QPushButton("Set logger time")
        self.clock_btn.setToolTip("Set the logger's clock to this PC's time")
        self.clock_btn.clicked.connect(self._start_clock_set)
        self.device_lbl = QLabel("Not connected")
        self.device_lbl.setTextInteractionFlags(Qt.TextSelectableByMouse)
        bar.addWidget(QLabel("Port"))
        bar.addWidget(self.port_box)
        bar.addWidget(refresh)
        bar.addWidget(self.connect_btn)
        bar.addWidget(self.clock_btn)
        bar.addSpacing(12)
        bar.addWidget(self.device_lbl, 1)
        root.addLayout(bar)

        split = QSplitter(Qt.Horizontal)
        split.addWidget(self._build_controls())
        split.addWidget(self._build_tabs())
        split.setStretchFactor(1, 1)
        split.setSizes([400, 900])
        root.addWidget(split, 1)
        self.setCentralWidget(central)

    def _build_controls(self) -> QWidget:
        panel = QWidget()
        lay = QVBoxLayout(panel)

        # --- session
        g = QGroupBox("Session")
        gl = QVBoxLayout(g)
        self.session_lbl = QLabel("—")
        self.session_lbl.setWordWrap(True)
        row = QHBoxLayout()
        self.start_btn = QPushButton("Start session")
        self.stop_btn = QPushButton("Save && close")
        self.discard_btn = QPushButton("Discard")
        self.start_btn.clicked.connect(self._start_session)
        self.stop_btn.clicked.connect(lambda: self._save_session())
        self.discard_btn.clicked.connect(self._discard_session)
        for b in (self.start_btn, self.stop_btn, self.discard_btn):
            row.addWidget(b)
        gl.addWidget(self.session_lbl)
        gl.addLayout(row)
        lay.addWidget(g)

        # --- selection
        g = QGroupBox("Quantity")
        gl = QFormLayout(g)
        self.q_box = QComboBox()
        self.q_box.currentIndexChanged.connect(self._quantity_changed)
        self.s_box = QComboBox()
        self.s_box.currentIndexChanged.connect(self._sensor_changed)
        gl.addRow("Quantity", self.q_box)
        gl.addRow("Sensor (zero / span)", self.s_box)
        self.readout_lbl = QLabel("—")
        self.readout_lbl.setWordWrap(True)
        mono = QFont("Consolas")
        mono.setStyleHint(QFont.Monospace)
        self.readout_lbl.setFont(mono)
        gl.addRow(self.readout_lbl)
        lay.addWidget(g)

        # --- steps
        g = QGroupBox("Calibration steps")
        box = QVBoxLayout(g)
        # How long each step averages: a setting on the logger (calavg), shown
        # as the logger reports it and changed there when edited here.
        row = QHBoxLayout()
        self.avg_spin = QSpinBox()
        self.avg_spin.setRange(P.AVG_MIN_S, P.AVG_MAX_S)
        self.avg_spin.setValue(P.AVG_DEFAULT_S)
        self.avg_spin.setSuffix(" s")
        self.avg_spin.setKeyboardTracking(False)      # act on Enter / arrows, not every digit
        self.avg_spin.setToolTip(self.AVG_TIP)
        self.avg_spin.valueChanged.connect(self._avg_changed)
        self.avg_lbl = QLabel("Each step averages")
        row.addWidget(self.avg_lbl)
        row.addWidget(self.avg_spin)
        row.addStretch(1)
        box.addLayout(row)
        grid = QGridLayout()
        box.addLayout(grid)
        self.zero_ref = _num_edit("0")
        self.zero_unit = QLabel("")
        self.zero_btn = QPushButton("Calibrate zero")
        self.zero_btn.clicked.connect(self._do_zero)
        grid.addWidget(QLabel("Zero reference"), 0, 0)
        grid.addWidget(self.zero_ref, 0, 1)
        grid.addWidget(self.zero_unit, 0, 2)
        grid.addWidget(self.zero_btn, 0, 3)
        self.span_ref = _num_edit()
        self.span_unit = QLabel("")
        self.span_btn = QPushButton("Calibrate span")
        self.span_btn.clicked.connect(self._do_span)
        self.span_lbl = QLabel("Span reference")
        grid.addWidget(self.span_lbl, 1, 0)
        grid.addWidget(self.span_ref, 1, 1)
        grid.addWidget(self.span_unit, 1, 2)
        grid.addWidget(self.span_btn, 1, 3)
        self.low_btn = QPushButton("Diff: low point")
        self.high_btn = QPushButton("Diff: high point")
        self.low_btn.clicked.connect(lambda: self._do_diff("low"))
        self.high_btn.clicked.connect(lambda: self._do_diff("high"))
        grid.addWidget(QLabel("Differential (both sensors)"), 2, 0, 1, 2)
        grid.addWidget(self.low_btn, 2, 2)
        grid.addWidget(self.high_btn, 2, 3)
        self.manual_btn = QPushButton("Enter values by hand…")
        self.manual_btn.clicked.connect(self._manual_entry)
        grid.addWidget(self.manual_btn, 3, 0, 1, 2)
        self.clear_btn = QPushButton("Clear stored points…")
        self.clear_btn.clicked.connect(self._clear_points)
        grid.addWidget(self.clear_btn, 3, 2, 1, 2)
        self.progress = QProgressBar()
        self.progress.setRange(0, P.AVG_DEFAULT_S)
        self.progress.setFormat("measuring %v / %m")
        self.progress.setVisible(False)
        grid.addWidget(self.progress, 4, 0, 1, 4)
        self.hint_lbl = QLabel("")
        self.hint_lbl.setWordWrap(True)
        self.hint_lbl.setStyleSheet("color: #555")
        grid.addWidget(self.hint_lbl, 5, 0, 1, 4)
        lay.addWidget(g)

        # --- files
        g = QGroupBox("Saved on this PC")
        gl = QVBoxLayout(g)
        self.folder_lbl = QLabel(str(self.store.folder))
        self.folder_lbl.setWordWrap(True)
        self.folder_lbl.setTextInteractionFlags(Qt.TextSelectableByMouse)
        row = QHBoxLayout()
        change = QPushButton("Change folder…")
        change.clicked.connect(self._choose_folder)
        open_btn = QPushButton("Open folder")
        open_btn.clicked.connect(lambda: QDesktopServices.openUrl(QUrl.fromLocalFile(str(self.store.folder))))
        self.export_btn = QPushButton("Export snapshot")
        self.export_btn.setToolTip("Write the logger's current coefficients to calibrations.csv")
        self.export_btn.clicked.connect(self._export_snapshot)
        for b in (change, open_btn, self.export_btn):
            row.addWidget(b)
        gl.addWidget(self.folder_lbl)
        gl.addLayout(row)
        # Backup / restore: everything the logger has stored, to a file and back.
        # For before flashing its filesystem, which erases the stored calibration.
        row = QHBoxLayout()
        self.backup_btn = QPushButton("Back up coefficients")
        self.backup_btn.setToolTip("Save every stored calibration point of this logger to a file")
        self.backup_btn.clicked.connect(self._backup)
        self.restore_btn = QPushButton("Restore from backup…")
        self.restore_btn.setToolTip("Write a backup's stored points back to the logger")
        self.restore_btn.clicked.connect(self._restore)
        row.addWidget(self.backup_btn)
        row.addWidget(self.restore_btn)
        gl.addLayout(row)
        lay.addWidget(g)
        lay.addStretch(1)

        scroll = QScrollArea()
        scroll.setWidgetResizable(True)
        scroll.setWidget(panel)
        scroll.setMinimumWidth(380)
        return scroll

    def _build_tabs(self) -> QWidget:
        tabs = QTabWidget()

        # --- live figure
        live = QWidget()
        ll = QVBoxLayout(live)
        opts = QHBoxLayout()
        self.window_box = QComboBox()
        for minutes in (2, 5, 10, 30, 60):
            self.window_box.addItem(f"last {minutes} min", minutes * 60)
        self.window_box.setCurrentIndex(2)
        self.window_box.currentIndexChanged.connect(
            lambda: self.plot.set_window(self.window_box.currentData()))
        self.follow_chk = QCheckBox("Follow")
        self.follow_chk.setChecked(True)
        self.follow_chk.toggled.connect(lambda on: self.plot.set_follow(on))
        self.raw_chk = QCheckBox("Raw")
        self.raw_chk.setChecked(True)
        self.cal_chk = QCheckBox("Calibrated")
        self.cal_chk.setChecked(True)
        for c in (self.raw_chk, self.cal_chk):
            c.toggled.connect(lambda _=None: self.plot.set_visible(self.raw_chk.isChecked(),
                                                                   self.cal_chk.isChecked()))
        clear = QPushButton("Clear")
        clear.setToolTip("Forget what was recorded for the shown quantity")
        clear.clicked.connect(lambda: self.plot.clear_data())
        for w in (self.window_box, self.follow_chk, self.raw_chk, self.cal_chk, clear):
            opts.addWidget(w)
        opts.addStretch(1)
        ll.addLayout(opts)
        self.plot = LivePlot()
        self.plot.getViewBox().sigRangeChangedManually.connect(
            lambda *_: self.follow_chk.setChecked(False))
        ll.addWidget(self.plot, 1)
        tabs.addTab(live, "Live")

        # --- coefficients
        self.table = QTableWidget(0, 16)
        self.table.setHorizontalHeaderLabels(
            ["Quantity", "Unit", "Sensor", "Gain", "Offset", "Calibration",
             "Zero ref", "Zero read", "Span ref", "Span read", "Diff low", "Diff high",
             "Zero done", "Span done", "Diff low done", "Diff high done"])
        self.table.horizontalHeader().setSectionResizeMode(QHeaderView.ResizeToContents)
        self.table.setEditTriggers(QTableWidget.NoEditTriggers)
        tabs.addTab(self.table, "Coefficients")

        # --- console
        con = QWidget()
        cl = QVBoxLayout(con)
        self.console = QPlainTextEdit()
        self.console.setReadOnly(True)
        self.console.setMaximumBlockCount(5000)
        mono = QFont("Consolas")
        mono.setStyleHint(QFont.Monospace)
        self.console.setFont(mono)
        self.hide_bg = QCheckBox("Hide background lines ([ap], [dbg], …)")
        self.hide_bg.setChecked(True)
        row = QHBoxLayout()
        self.cmd_edit = QLineEdit()
        self.cmd_edit.setPlaceholderText("Command, e.g. show_cal")
        self.cmd_edit.returnPressed.connect(self._send_typed)
        send = QPushButton("Send")
        send.clicked.connect(self._send_typed)
        row.addWidget(self.cmd_edit, 1)
        row.addWidget(send)
        cl.addWidget(self.hide_bg)
        cl.addWidget(self.console, 1)
        cl.addLayout(row)
        tabs.addTab(con, "Console")
        return tabs

    # =========================================================== connection ==
    def _refresh_ports(self, auto: bool = False):
        """Fill the port list. Done at start, by the ↻ button, and on its own
        (auto) whenever the set of ports changes while not connected, so a
        logger plugged in later turns up and is selected without a click."""
        self.last_scan = time.time()
        ports = list_ports()
        devs = tuple(dev for dev, _, _ in ports)
        if auto and devs == self.port_devs:
            return
        before = set(self.port_devs)
        current = self.port_box.currentData() if auto else self.settings.value("port", "")
        self.port_devs = devs
        self.port_box.clear()
        for dev, desc, _ in ports:
            self.port_box.addItem(f"{dev} - {desc}", dev)
        # Always offered: the logger's own hotspot, for a PC that has joined it.
        self.port_box.addItem(f"WiFi - the logger's hotspot ({HOTSPOT_IP})", WIFI_TARGET)
        self.port_box.setItemData(self.port_box.count() - 1, WIFI_TIP, Qt.ToolTipRole)
        loggers = [dev for dev, _, logger in ports if logger]
        new_loggers = [dev for dev in loggers if dev not in before]
        pick = (new_loggers[0] if auto and new_loggers
                else current if current in devs or current == WIFI_TARGET
                else loggers[0] if loggers else None)
        i = self.port_box.findData(pick)
        if i >= 0:
            self.port_box.setCurrentIndex(i)
        if self.link._worker is None:
            if loggers:
                self.statusBar().showMessage("Choose the logger's port and press Connect")
            else:
                self.statusBar().showMessage("No logger found on USB - plug it in (the port "
                                             "list updates by itself), or join its WiFi "
                                             "hotspot and choose WiFi")

    def _toggle_connect(self):
        if self.link._worker:
            if self._may_leave("disconnect"):
                self._disconnect()
            return
        port = self.port_box.currentData()
        if not port:
            QMessageBox.warning(self, "No port", "No serial port found. Is the logger plugged in?")
            return
        self.settings.setValue("port", port)
        self.connect_btn.setText("Disconnect")
        self.link.open(port)

    def _disconnect(self):
        self.link.close()
        self.phase = ""
        self.clock_ok = False
        self.info_wait = None
        self.connect_btn.setText("Connect")
        self.device_lbl.setText("Not connected")
        self._set_enabled()
        self._refresh_ports(auto=True)

    def _on_link_state(self, up: bool, msg: str):
        self.statusBar().showMessage(msg)
        self._log(f"# {msg}")
        if self.saving and not up:
            self._save_failed("The connection was lost before the logger confirmed the save.")
        self.clearing = None
        if up:
            self.saved_note = ""
            # The logger keeps step times since its power-on, and a USB
            # (re)connection may follow a reset: start the timing hints afresh.
            self.zero_time.clear()
            self.diff_low_time.clear()
            self.phase = "info1"
            self._ask_info()
        else:
            self.clock_ok = False
            self.phase = ""
            self.info_wait = None
        self._set_enabled()

    def _ask_info(self):
        """Send calinfo and start waiting for its @info, so _tick can tell when
        no answer comes."""
        if not self.link.connected:
            return
        self.link.send(P.CMD_INFO)
        self.info_wait = time.time()
        self.info_resent = False

    def _check_info_wait(self):
        if self.info_wait is None or not self.link.connected:
            return
        waited = time.time() - self.info_wait
        if waited > INFO_TIMEOUT_S:
            # Stop waiting, but leave the phase: a late @info still carries on
            self.info_wait = None
            target = self.port_box.currentData() or ""
            port = describe(target) if target else "this port"
            if is_wifi(target):
                msg = (f"No answer from the logger on {port}. Its firmware may be older than "
                       "this connection (calibrating over WiFi needs firmware from December "
                       "2026 or later); connect over USB instead.")
            else:
                msg = (f"No answer from a logger on {port}. Either this is not the logger's "
                       f"port, or its firmware is older than the calibrator (it needs "
                       f"{MIN_FIRMWARE} or later: pio run -e esp32s3-devkitc -t upload). The "
                       "Console tab shows what the port prints, and commands can still be "
                       "typed there.")
            self.device_lbl.setText(f'<span style="color:#b00020">No answer from a logger on '
                                    f'{port} - see the status bar</span>')
            self.statusBar().showMessage(msg)
            self._log(f"# {msg}")
        elif waited > INFO_RESEND_S and not self.info_resent:
            self.info_resent = True
            self.link.send(P.CMD_INFO)

    def _start_clock_set(self):
        """Send settime just after a whole second on the PC clock, so the logger's
        whole-second clock lands as close as it can to the PC's."""
        if not self.link.connected:
            return
        self.phase = "settime"
        frac = time.time() % 1.0
        delay_ms = int(((1.0 - frac) + 0.05) * 1000) % 1000
        QTimer.singleShot(delay_ms, self._send_settime)
        self._set_enabled()

    def _send_settime(self):
        now = datetime.now(timezone.utc)
        self.link.send(P.cmd_settime(now))
        self._log(f"> {P.cmd_settime(now)}")
        self.phase = "info2"
        QTimer.singleShot(1500, self._ask_info)

    def _on_info(self, info: P.LoggerInfo):
        self.info = info
        self.info_wait = None
        offset = None if info.utc is None else int(info.utc - int(time.time()))
        self.clock_offset = offset
        off_txt = "no clock" if offset is None else f"clock {offset:+d} s from PC"
        self.device_lbl.setText(f"<b>{info.dev}</b> · {info.board} · MAC {info.mac} · "
                                f"firmware {info.ver} · {off_txt} ({info.clock})")
        clock_right = offset is not None and abs(offset) <= CLOCK_TOLERANCE_S
        self._show_avg(info.avg)
        if self.phase == "info1":
            if clock_right:
                self._become_ready(True, f"Connected to {info.dev}. Its clock agrees with "
                                         f"this PC ({offset:+d} s). Ready.")
            else:
                self._offer_clock_set(info, offset)
        elif self.phase == "info2":
            if clock_right:
                self._become_ready(True, f"Logger time set from this PC ({offset:+d} s). Ready.")
            else:
                self._become_ready(False, f"The logger's clock is still {off_txt}.")
                QMessageBox.warning(
                    self, "Time not set",
                    f"The logger's clock is still {off_txt} after setting it. "
                    "Calibration is blocked so no record carries a wrong time.\n\n"
                    "Check the PC clock, then press 'Set logger time'.")
        self._set_enabled()

    def _show_avg(self, seconds: Optional[int]):
        """The averaging period as the logger reports it (None: firmware without calavg)."""
        self.avg_supported = seconds is not None
        if seconds is not None:
            self.avg_s = int(seconds)
            self.avg_spin.blockSignals(True)            # showing it is not changing it
            self.avg_spin.setValue(self.avg_s)
            self.avg_spin.blockSignals(False)
        else:
            self.avg_s = P.AVG_DEFAULT_S
        self.avg_spin.setToolTip(
            self.AVG_TIP if self.avg_supported else
            "This logger's firmware always averages 10 s; newer firmware lets you set it here.")

    def _avg_changed(self, seconds: int):
        """Store a new averaging period on the logger, then read it back."""
        if not (self.link.connected and self.phase == "ready" and self.avg_supported):
            return
        if seconds == self.avg_s:
            return
        cmd = P.cmd_avg(seconds)
        self.link.send(cmd)
        self._log(f"> {cmd}")
        self.avg_s = seconds
        self.statusBar().showMessage(f"Calibration steps now average {seconds} s", 8000)
        QTimer.singleShot(800, self._ask_info)          # the @info reply confirms it

    def _flag_scheme(self) -> int:
        """Which meaning the logger's calibration flags have (protocol.FLAG_TEXT)."""
        return self.info.flags if self.info else 2

    def _step_timeout(self) -> float:
        """How long to wait for a step's result: its readings (~1.05 s each) plus slack."""
        return max(STEP_TIMEOUT_S, self.avg_s * 1.1 + 15)

    def _offer_clock_set(self, info: P.LoggerInfo, offset: Optional[int]):
        """The logger's clock is off (or it has none): ask before changing it."""
        self.phase = "ask"                 # a late duplicate @info must not ask twice
        pc = datetime.now(timezone.utc)
        if offset is None:
            what = "has no valid time"
        else:
            logger = datetime.fromtimestamp(info.utc, timezone.utc)
            what = (f"is {_fmt_offset(offset)} {'ahead of' if offset > 0 else 'behind'} "
                    f"this PC\n\nLogger:  {logger:%Y-%m-%d %H:%M:%S} UTC\n"
                    f"This PC: {pc:%Y-%m-%d %H:%M:%S} UTC")
        answer = QMessageBox.question(
            self, "Set the logger's time?",
            f"The clock of {info.dev or 'the logger'} {what}\n\n"
            "Set it to this PC's time now? Calibration needs the two within "
            f"±{CLOCK_TOLERANCE_S} s, so it stays blocked until the time is set.",
            QMessageBox.Yes | QMessageBox.No, QMessageBox.Yes)
        if not self.link.connected:
            return
        if answer == QMessageBox.Yes:
            self.statusBar().showMessage("Setting the logger's time from this PC…")
            self._start_clock_set()
        else:
            self._become_ready(False, "Logger time not set: calibration is blocked until "
                                      "you press 'Set logger time'.")

    def _become_ready(self, clock_ok: bool, msg: str):
        self.clock_ok = clock_ok
        self.phase = "ready"
        self.statusBar().showMessage(msg)
        self.link.send(P.CMD_CAL)
        self._set_enabled()

    # ================================================================= lines ==
    def _on_line(self, line: str):
        parsed = P.parse_line(line)
        if not (self.hide_bg.isChecked() and line.lstrip().startswith("[")):
            self._log(line)
        if parsed is None:
            if P.is_message_line(line) and time.time() < self.message_until:
                self.statusBar().showMessage(f"Logger: {line.strip()}", 15000)
            return
        kind, p = parsed
        try:
            if kind == "info":
                self._on_info(P.LoggerInfo.from_payload(p))
            elif kind == "cal":
                self._on_cal(P.CalSnapshot.from_payload(p), p)
            elif kind == "put":
                self._on_put(p)
            elif kind == "live":
                self._on_live(P.Live.from_payload(p))
            elif kind == "sample":
                self._on_sample(P.Sample.from_payload(p))
            elif kind == "step":
                self._on_step(P.Step.from_payload(p))
        except (TypeError, ValueError, KeyError) as e:
            self._log(f"# could not read {kind} line: {e}")

    def _on_cal(self, snap: P.CalSnapshot, payload: Optional[dict] = None):
        first = self.snap is None
        names_changed = first or [q.name for q in snap.quantities] != [q.name for q in self.snap.quantities]
        self.snap = snap
        if self.live:                      # the newest word on the session, until the next @live
            self.live = replace(self.live, open=snap.open, pending=snap.pending)
        if names_changed:
            current = self.q_box.currentData() or self.settings.value("quantity", "")
            self.q_box.blockSignals(True)
            self.q_box.clear()
            for q in snap.quantities:
                self.q_box.addItem(f"{q.name} ({q.unit})", q.name)
            i = self.q_box.findData(current)
            self.q_box.setCurrentIndex(i if i >= 0 else 0)
            self.q_box.blockSignals(False)
            self._quantity_changed()
        self._fill_table()
        if self.backup_pending and self.info and payload is not None:
            self.backup_pending = False
            self._write_backup(payload, snap)
        if self.restore and self.restore["phase"] == "verifying" and not snap.open:
            self._finish_restore(snap)
        # "save" and "restore" are recorded only once the logger has closed the
        # session, which it does when the values are stored. While it is open,
        # this is an answer from before the save, or the save failed (_tick tells).
        closing = self.snapshot_event in ("save", "restore")
        if self.snapshot_event and self.info and not (closing and snap.open):
            event, session_id = self.snapshot_event, self.session_id
            self.snapshot_event = ""
            if closing:
                self.session_id = ""
            saving, self.saving = self.saving, None
            if event == "save":
                self.saved_note = f"Saved on the logger at {datetime.now():%H:%M}."
                self.session_lbl.setText(self.saved_note)
            error = None
            try:
                path = self.store.write_snapshot(snap, self.info, session_id, event)
                self.statusBar().showMessage(
                    ("Saved on the logger. " if event == "save" else "")
                    + f"Coefficients written to {path}", 15000)
            except OSError as e:
                error = e
            self._set_enabled()
            if error:
                self._warn_file(error, "The logger has saved the calibration, but this PC's "
                                       "record of it" if event == "save" else "The coefficients")
            if saving and saving["then"] == "close":
                self.close()
            elif saving and saving["then"] == "disconnect":
                self._disconnect()

    def _warn_file(self, e: OSError, what: str):
        self._log(f"# could not write: {e}")
        QMessageBox.warning(
            self, "File not written",
            f"{what} could not be written to {self.store.folder}:\n{e}\n\n"
            "Is the file open in another program, such as Excel? Close it there, then use "
            "Export coefficients to write them again.")

    def _on_live(self, live: P.Live):
        self.live = live
        if live.open and not self.session_id:
            # Joined a session somebody else opened (the web page, the console)
            self.session_id = "joined-" + iso(time.time())
        if not live.open and not self.snapshot_event:
            self.session_id = ""
        if self.saving:
            txt = "<b>Saving…</b> Leave the logger switched on."
        elif live.open:
            self.saved_note = ""
            txt = f"<b>Open</b> - {live.pending} change(s) not saved yet"
            if live.pending:
                txt += ". They are lost if the logger loses power before Save & close."
        else:
            txt = f"{self.saved_note} No session. Start one to calibrate; nothing is stored until Save & close."
        if live.running:
            txt += "<br><i>measuring…</i>"
        self.session_lbl.setText(txt)
        # Every quantity goes into its own history, so switching quantity shows
        # what was recorded all along (with firmware that answers calstat/all).
        now = time.time()
        for r in live.readings:
            self.plot.add_live(r.sensor, r.raw, r.cal, now, quantity=r.quantity, redraw=False)
        self.plot.refresh()
        self._update_readout()
        self._set_enabled()

    def _update_readout(self):
        """The shown quantity's latest readings, from the last @live."""
        q = self._q()
        lines = []
        for r in (self.live.of(q.name) if self.live and q else []):
            sd = self.plot.stability(r.sensor)
            lines.append(f"s{r.sensor}: raw {_fmt(r.raw)}  cal {_fmt(r.cal)} {q.unit}"
                         f"  [{P.flag_text(r.flag, self._flag_scheme())}]"
                         + ("" if sd is None else f"  σ10s {sd:.3g}"))
        self.readout_lbl.setText("\n".join(lines) if lines else "—")

    def _on_sample(self, s: P.Sample):
        self.plot.add_sample(s.sensor, s.value, quantity=s.quantity)
        if self.pending_step:
            total = s.total or self.progress.maximum()
            if total != self.progress.maximum():
                self.progress.setRange(0, total)
            self.progress.setValue(min(total, s.index))

    def _on_step(self, st: P.Step):
        q = self.snap.quantity(st.quantity) if self.snap else None
        file_error = None
        if self.info:
            try:
                self.store.write_step(st, self.info, self.session_id, q.unit if q else "")
            except OSError as e:
                file_error = e
        now = time.time()
        if st.ok and st.kind == "zero" and not st.manual:
            self.zero_time[(st.quantity, st.sensor)] = now
        if st.ok and st.kind == "diff" and st.point == "low":
            self.diff_low_time[st.quantity] = now
        unit = q.unit if q else ""
        what = f"s{st.sensor} {st.kind}" + (f" {st.point}" if st.point else "")
        text = (f"{what}: ✓ {_fmt(st.meas, 5)} {unit}" if st.ok and not st.err
                else f"{what}: ✓ {st.err}" if st.ok
                else f"{what}: ✗ {st.err}")
        if st.quantity == self.q_box.currentData() and not st.manual:
            # One label per sensor; the region closes on the first result
            self.plot.mark_result(text, st.ok)
        self.statusBar().showMessage(f"{st.quantity} {text}", 20000)
        first_result = self.pending_step is not None
        self.pending_step = None
        self.progress.setVisible(False)
        self.link.send(P.CMD_CAL)
        self._set_enabled()
        if first_result and not st.ok:
            # A rejection changes nothing on the logger, so it must not pass
            # unnoticed in the status bar. Once per step: a differential step
            # reports both sensors with the same reason.
            step = f"{st.kind} {st.point}" if st.point else st.kind
            QMessageBox.warning(
                self, "Calibration step rejected",
                f"{st.quantity} {step} was rejected: {st.err or f'code {st.code}'}.\n\n"
                "Nothing was changed on the logger.")
        if file_error:
            self._log(f"# could not write: {file_error}")
            if first_result:                # once per step, like the rejection above
                QMessageBox.warning(
                    self, "File not written",
                    f"The step was done on the logger, but could not be added to the step log in "
                    f"{self.store.folder}:\n{file_error}\n\n"
                    "Is the file open in another program, such as Excel?")

    # ============================================================= actions ==
    def _quantity_changed(self):
        q = self._q()
        if not q:
            return
        self.settings.setValue("quantity", q.name)
        self.s_box.blockSignals(True)
        self.s_box.clear()
        for s in range(q.count):
            self.s_box.addItem(str(s), s)
        self.s_box.blockSignals(False)
        self.zero_unit.setText(q.zero_unit)
        span_label = q.span_unit
        if q.name == "h2o":
            span_label += "  (dew point of the generator)"
        self.span_unit.setText(span_label)
        for w in (self.span_lbl, self.span_ref, self.span_unit, self.span_btn):
            w.setVisible(q.has_span)
        self.zero_btn.setText("Calibrate zero" if q.has_span else "Set offset")
        self.plot.set_quantity(q.name, q.unit)
        self._update_readout()
        self._sensor_changed()

    def _sensor_changed(self):
        q = self._q()
        if q and self.link.connected:
            self.link.send(P.cmd_select(q.name, self._s()))
        self._set_enabled()

    def _q(self) -> Optional[P.Quantity]:
        if not self.snap:
            return None
        return self.snap.quantity(self.q_box.currentData())

    def _s(self) -> int:
        return int(self.s_box.currentData() or 0)

    def _send(self, cmd: str):
        self._log(f"> {cmd}")
        self.message_until = time.time() + MESSAGE_WINDOW_S
        self.link.send(cmd)

    def _start_session(self):
        self.session_id = iso(time.time())
        self._send(P.CMD_START)

    def _save_session(self, then: str = ""):
        """Ask the logger to save. It counts as saved only when an @cal shows the
        session closed (_on_cal); without one, _tick reports a failure.
        then: what to do after a confirmed save ("close" or "disconnect")."""
        self.saving = {"t": time.time(), "resent": False, "then": then or ""}
        self.snapshot_event = "save"
        self._send(P.CMD_STOP)
        self._send(P.CMD_CAL)
        self.session_lbl.setText("<b>Saving…</b> Leave the logger switched on.")
        self._set_enabled()

    def _check_save(self):
        if not self.saving:
            return
        waited = time.time() - self.saving["t"]
        if waited > SAVE_TIMEOUT_S:
            self._save_failed("The logger did not confirm the save.")
        elif waited > SAVE_RESEND_S and not self.saving["resent"]:
            self.saving["resent"] = True
            self.link.send(P.CMD_CAL)

    def _save_failed(self, why: str):
        self.saving = None
        if self.snapshot_event == "save":
            self.snapshot_event = ""
        self._set_enabled()
        QMessageBox.warning(
            self, "Not saved",
            f"{why}\n\nThe calibration may not be stored, and unsaved values are lost if the "
            "logger loses power. Leave it switched on and check the Session box: if it says "
            "Open, press Save & close again. The Console tab shows what the logger answered.")

    def _may_leave(self, then: str) -> bool:
        """Whether the window may close ("close") or the link ("disconnect") now.
        With unsaved values on the logger, ask; if they are to be saved first,
        this says no and _on_cal carries on once the logger has confirmed it."""
        if not self.link.connected:
            return True
        if self.saving:
            self.saving["then"] = then
            return False
        if self.restore:
            QMessageBox.information(self, "Restore running",
                                    "A restore is still running. Wait until it is finished.")
            return False
        if self.clearing:                  # takes a moment
            self.statusBar().showMessage("Still clearing points - try again in a moment", 5000)
            return False
        measuring = bool(self.pending_step or (self.live and self.live.running))
        state = self.live or self.snap
        pending = state.pending if state and state.open else 0
        if not pending and not measuring:
            return True
        answer = self._ask_unsaved(pending, measuring)
        if answer == "save":
            self._save_session(then)
        return answer == "leave"

    def _ask_unsaved(self, pending: int, measuring: bool) -> str:
        """"save", "leave" or "cancel". While a step is measuring, saving is not
        offered: the session would close before its result is in."""
        box = QMessageBox(self)
        box.setIcon(QMessageBox.Warning)
        box.setWindowTitle("Calibration not saved")
        box.setText("A calibration step is still measuring." if measuring else
                    f"{pending} calibration value(s) are not saved on the logger yet.")
        box.setInformativeText(
            "Unsaved values are lost if the logger loses power. If you leave the session open, "
            "keep the logger switched on: it normally saves by itself after 30 minutes without "
            "a calibration step.")
        save = None if measuring else box.addButton("Save && close", QMessageBox.AcceptRole)
        leave = box.addButton("Leave session open", QMessageBox.DestructiveRole)
        cancel = box.addButton(QMessageBox.Cancel)
        box.setDefaultButton(save or cancel)
        box.setEscapeButton(cancel)
        box.exec()
        clicked = box.clickedButton()
        return "save" if save and clicked is save else "leave" if clicked is leave else "cancel"

    def _discard_session(self):
        n = self.live.pending if self.live else 0
        if QMessageBox.question(self, "Discard session",
                                f"Throw away {n} unsaved change(s)? Nothing is written.") != QMessageBox.Yes:
            return
        self._send(P.CMD_DISCARD)
        self._send(P.CMD_CAL)

    def _export_snapshot(self):
        self.snapshot_event = "export"
        self._send(P.CMD_CAL)

    # -------------------------------------------------------- backup/restore --
    def _backup(self):
        self.backup_pending = True
        self.snapshot_event = "backup"          # the same moment also goes to calibrations.csv
        self._send(P.CMD_CAL)

    def _write_backup(self, payload: dict, snap: P.CalSnapshot):
        now = time.time()
        path = self.store.folder / B.backup_filename(self.info, now)
        B.save_backup(path, B.make_backup(payload, self.info, now))
        stored = sum(1 for q in snap.quantities for s in q.sensors
                     for v in s.points.values() if v is not None)
        note = ("\n\nA session is open: the backup includes its unsaved values."
                if snap.open and snap.pending else "")
        QMessageBox.information(self, "Backed up",
                                f"{stored} stored calibration point(s) saved to\n{path}{note}")

    def _restore(self):
        if not self.snap or not self.info:
            return
        if self.live and self.live.open:
            QMessageBox.information(self, "Restore",
                                    "A calibration session is open. Save or discard it first - "
                                    "the restore runs in a session of its own.")
            return
        path, _ = QFileDialog.getOpenFileName(self, "Restore calibration from a backup",
                                              str(self.store.folder),
                                              "Calibration backups (calbackup_*.json);;JSON files (*.json)")
        if not path:
            return
        try:
            b = B.load_backup(Path(path))
        except ValueError as e:
            QMessageBox.warning(self, "Restore", str(e))
            return
        lg = b.logger
        src = f"{lg.get('dev', '?')} (MAC {lg.get('mac', '?')}), backed up {b.doc.get('created_pc_utc', '?')}"
        if b.mac and self.info.mac and b.mac != self.info.mac:
            if QMessageBox.warning(
                    self, "Different logger",
                    f"This backup is from {src}.\nThe connected logger is {self.info.dev} "
                    f"(MAC {self.info.mac}).\n\nCalibration belongs to the individual sensors; "
                    "restoring another logger's values is only right if the sensors moved "
                    "with them. Restore anyway?",
                    QMessageBox.Yes | QMessageBox.No, QMessageBox.No) != QMessageBox.Yes:
                return
        plan = B.plan_restore(b.snap, self.snap)
        if not plan.puts:
            QMessageBox.information(self, "Restore", "Nothing in this backup matches this logger's sensors.")
            return
        skipped = ("\n\nSkipped: " + ", ".join(plan.skipped)) if plan.skipped else ""
        if QMessageBox.question(
                self, "Restore calibration",
                f"From {src}:\n\nwrite {plan.values} stored point(s) and clear {plan.clears} "
                f"that were empty in the backup. Quantities and sensors the backup does not "
                f"mention are left as they are.{skipped}\n\n"
                "This runs in its own session and is saved in one write at the end.") != QMessageBox.Yes:
            return
        self.restore = {"backup": b, "queue": list(plan.puts), "done": 0,
                        "total": len(plan.puts), "phase": "putting", "t": time.time(),
                        "expect": None}
        self.session_id = "restore-" + iso(time.time())
        self.progress.setRange(0, len(plan.puts))
        self.progress.setFormat("restoring %v / %m")
        self.progress.setValue(0)
        self.progress.setVisible(True)
        self._send(P.CMD_START)
        self._restore_next()
        self._set_enabled()

    def _restore_next(self):
        r = self.restore
        if r["queue"]:
            name, value = r["queue"].pop(0)
            r["expect"] = name
            r["t"] = time.time()
            self.link.send(P.cmd_put(name, value))     # not logged: sixty lines of noise
            return
        # All acknowledged: save in one write, then read back to verify
        r["phase"] = "verifying"
        r["t"] = time.time()
        self.snapshot_event = "restore"
        self._send(P.CMD_STOP)
        self._send(P.CMD_CAL)

    def _on_put(self, p: dict):
        if self.clearing:
            if p.get("name") == self.clearing["expect"]:
                if p.get("ok"):
                    self._clear_next()
                else:
                    self._clear_failed(f"the logger has no value called {p.get('name')}")
            return
        r = self.restore
        if not r or r["phase"] != "putting" or p.get("name") != r["expect"]:
            return
        if not p.get("ok"):
            self._abort_restore(f"the logger has no value called {p.get('name')}")
            return
        r["done"] += 1
        self.progress.setValue(r["done"])
        self._restore_next()

    def _abort_restore(self, why: str):
        self._send(P.CMD_DISCARD)
        self._send(P.CMD_CAL)
        self.restore = None
        self.snapshot_event = ""
        self.session_id = ""
        self._reset_progress()
        QMessageBox.warning(self, "Restore stopped",
                            f"Restore stopped: {why}.\n\nThe session was discarded, so nothing "
                            "was changed on the logger.")
        self._set_enabled()

    def _finish_restore(self, snap: P.CalSnapshot):
        b = self.restore["backup"]
        self.restore = None
        self._reset_progress()
        diffs = B.compare(b.snap, snap)
        if not diffs:
            QMessageBox.information(self, "Restored",
                                    "Calibration restored and saved. The logger now holds "
                                    "exactly the backed-up points.")
        else:
            QMessageBox.warning(
                self, "Restored, with differences",
                "Calibration restored and saved, but these points differ from the backup "
                "when read back. When saving, the logger fills in points it can derive "
                "from others, which can add values the backup did not have:\n\n"
                + "\n".join(diffs[:20]) + ("\n…" if len(diffs) > 20 else ""))
        self._set_enabled()

    def _reset_progress(self):
        self.progress.setVisible(False)
        self.progress.setRange(0, self.avg_s)
        self.progress.setFormat("measuring %v / %m")

    def _begin_step(self, cmd: str, label: str):
        self._send(cmd)
        self.plot.mark_sent(label)
        self.pending_step = {"t": time.time(), "label": label}
        self.progress.setFormat("measuring %v / %m")
        self.progress.setRange(0, self.avg_s)
        self.progress.setValue(0)
        self.progress.setVisible(True)
        self._set_enabled()

    def _do_zero(self):
        q = self._q()
        ref = _parse(self.zero_ref)
        if not q or ref is None:
            QMessageBox.information(self, "Zero", "Enter the zero reference value first.")
            return
        self._begin_step(P.cmd_zero(q.name, self._s(), ref), f"s{self._s()} zero {ref:g}")

    def _do_span(self):
        q = self._q()
        ref = _parse(self.span_ref)
        if not q or ref is None:
            QMessageBox.information(self, "Span", "Enter the span reference value first.")
            return
        s = self._s()
        if self._has_points(q, "zero", s) and not self._confirm_old(
                q, f"sensor {s}'s stored {q.name} zero", self._zero_done(q, s)):
            return
        self._begin_step(P.cmd_span(q.name, self._s(), ref), f"s{self._s()} span {ref:g}")

    def _do_diff(self, point: str):
        q = self._q()
        if not q:
            return
        if point == "high" and not self._confirm_old(
                q, f"the stored {q.name} low point", self._low_done(q)):
            return
        self._begin_step(P.cmd_diff(q.name, point), f"diff {point}")

    @staticmethod
    def _has_points(q: P.Quantity, kind: str, sensor: Optional[int] = None) -> bool:
        """Whether the logger holds a zero for this sensor ("zero"), or a
        differential low point, which is one reading of both sensors ("low")."""
        if kind == "low":
            return len(q.sensors) >= 2 and all(s.points.get("ref_diff") is not None
                                               for s in q.sensors[:2])
        return any(s.sensor == sensor and s.points.get("ref_zero") is not None
                   and s.points.get("sen_zero") is not None for s in q.sensors)

    # When a point was measured: seen here, or the date the logger keeps
    def _zero_done(self, q: P.Quantity, sensor: int) -> Optional[float]:
        stored = next((s.times.get("zero") for s in q.sensors if s.sensor == sensor), None)
        return max(self.zero_time.get((q.name, sensor)) or 0, stored or 0) or None

    def _low_done(self, q: P.Quantity) -> Optional[float]:
        return max(self.diff_low_time.get(q.name) or 0, q.t_low or 0) or None

    def _confirm_old(self, q: P.Quantity, what: str, done_at: Optional[float]) -> bool:
        """The logger builds on a stored point however old it is. Ask first when it
        is old or has no date.
        Temperature sensors hardly drift and never had a limit: not asked."""
        if q.name == "temperature":
            return True
        age = None if done_at is None else time.time() - done_at
        if age is not None and age <= P.OLD_POINT_S:
            return True
        when = ("has no date, so its age is not known" if age is None
                else f"is {_fmt_offset(int(age))} old")
        if QMessageBox.question(
                self, "Use the stored point?",
                f"This step builds on {what}, which {when}.\n\nIf the sensor has drifted since "
                "then, the result will be off. Use it anyway?",
                QMessageBox.Yes | QMessageBox.No, QMessageBox.Yes) != QMessageBox.Yes:
            return False
        return self.link.connected and self.phase == "ready"

    def _manual_entry(self):
        q = self._q()
        if not q:
            return
        d = ManualEntryDialog(q, self._s(), self)
        if d.exec() != QDialog.Accepted:
            return
        kind, sensor, ref, meas = d.values()
        if ref is None or meas is None:
            QMessageBox.information(self, "Enter values", "Both values are needed.")
            return
        self._send(P.cmd_set(kind, q.name, sensor, ref, meas))

    def _clear_points(self):
        q = self._q()
        if not q:
            return
        d = ClearPointsDialog(q, self)
        if d.exec() != QDialog.Accepted:
            return
        self._start_clearing(q, d.chosen(), d.names())

    def _start_clearing(self, q: P.Quantity, chosen: list[tuple], names: list[str]):
        # The dialog may have been open while the session ended or the link dropped
        if not names or not (self.link.connected and self.live and self.live.open):
            return
        for kind, sensor in chosen:
            if kind == "zero":
                self.zero_time.pop((q.name, sensor), None)
            elif kind == "diff":
                self.diff_low_time.pop(q.name, None)
        # One at a time, each acknowledged by @put, like a restore
        self.clearing = {"queue": list(names), "expect": None, "t": 0.0,
                         "text": f"{q.name}: {len(chosen)} point(s) cleared"}
        self._clear_next()
        self._set_enabled()

    def _clear_next(self):
        c = self.clearing
        if c["queue"]:
            c["expect"], c["t"] = c["queue"].pop(0), time.time()
            self._send(P.cmd_put(c["expect"], None))
            return
        self.clearing = None
        self.statusBar().showMessage(f"{c['text']}. Press Save & close to keep this.", 20000)
        self.link.send(P.CMD_CAL)
        self._set_enabled()

    def _clear_failed(self, why: str):
        self.clearing = None
        self.link.send(P.CMD_CAL)
        self._set_enabled()
        QMessageBox.warning(self, "Not cleared",
                            f"Not every point was cleared: {why}.\n\nNothing is saved yet. The "
                            "Coefficients tab shows what is left; try again, or press Discard to "
                            "go back to the stored points.")

    def _choose_folder(self):
        folder = QFileDialog.getExistingDirectory(self, "Where to save calibration files",
                                                  str(self.store.folder))
        if folder:
            self.store = Store(Path(folder))
            self.settings.setValue("folder", folder)
            self.folder_lbl.setText(folder)

    def _send_typed(self):
        cmd = self.cmd_edit.text().strip()
        if cmd and self.link.connected:
            self._send(cmd)
            self.cmd_edit.clear()

    # ============================================================== periodic ==
    def _tick(self):
        self.plot.tick()
        if self.link._worker is None and time.time() - self.last_scan >= PORT_SCAN_S:
            self._refresh_ports(auto=True)
        self._check_info_wait()
        # Every other tick: reading every sensor keeps the logger busy for about
        # 0.3 s, a third of its time at once a second. The 0.25 s slack
        # absorbs timer jitter, which would otherwise skip to every third tick.
        now = time.time()
        if (self.link.connected and self.phase == "ready"
                and now - self.last_live >= LIVE_EVERY_S - 0.25):
            self.last_live = now
            self.link.send(P.CMD_LIVE)
        if self.clearing and time.time() - self.clearing["t"] > PUT_TIMEOUT_S:
            self._clear_failed(f"no answer for {self.clearing['expect']}")
        if (self.restore and self.restore["phase"] == "putting"
                and time.time() - self.restore["t"] > PUT_TIMEOUT_S):
            self._abort_restore(f"no answer for {self.restore['expect']}")
        elif (self.restore and self.restore["phase"] == "verifying"
                and time.time() - self.restore["t"] > STEP_TIMEOUT_S):
            self.restore = None
            self.snapshot_event = ""
            self._reset_progress()
            QMessageBox.warning(self, "Restore", "The values were sent, but the logger did not "
                                "confirm that they are saved. Leave it switched on and check the "
                                "Session box: if it says Open, press Save & close. Then check "
                                "the Coefficients tab.")
            self._set_enabled()
        if self.pending_step and time.time() - self.pending_step["t"] > self._step_timeout():
            self.plot.mark_result("no result - see the Console tab", False)
            self.pending_step = None
            self.progress.setVisible(False)
            self._set_enabled()
        self._check_save()
        self._update_hints()

    def _update_hints(self):
        q = self._q()
        if not q:
            self.hint_lbl.setText("")
            return
        now = time.time()
        hints = []
        if q.has_span:
            t0 = self.zero_time.get((q.name, self._s()))
            if t0 is not None and now - t0 < P.SPAN_MIN_S:
                hints.append(f"Span: allowed in {P.SPAN_MIN_S - (now - t0):.0f} s (let the gas settle).")
            elif t0 is not None or self._has_points(q, "zero", self._s()):
                done = self._zero_done(q, self._s())
                hints.append("Span: allowed, " + (
                    f"zero done {_fmt_offset(int(now - done))} ago." if done
                    else "uses the zero stored earlier."))
            else:
                hints.append("Span: do the zero of this sensor first.")
        if q.has_diff:
            t0 = self.diff_low_time.get(q.name)
            if t0 is not None and now - t0 < P.DIFF_HIGH_MIN_S:
                hints.append(f"Differential high: allowed in {P.DIFF_HIGH_MIN_S - (now - t0):.0f} s.")
            elif t0 is not None or self._has_points(q, "low"):
                done = self._low_done(q)
                hints.append("Differential high: allowed, " + (
                    f"low point done {_fmt_offset(int(now - done))} ago." if done
                    else "uses the low point stored earlier."))
            else:
                hints.append("Differential: set the low point first.")
        if self._flag_scheme() >= 2 and len(q.sensors) == 2:
            for s, other in (q.sensors, q.sensors[::-1]):
                if s.flag in (5, 6):
                    newer = (", which are newer than its own zero and span"
                             if all(s.points.get(k) is not None for k in P.POINT_KEYS[:4]) else "")
                    hints.append(f"Sensor {s.sensor} follows sensor {other.sensor} through the "
                                 f"differential points{newer}: calibrating sensor {other.sensor} "
                                 "changes both. Clear the differential to separate them.")
            if all(s.flag == 2 for s in q.sensors) and self._has_points(q, "low"):
                hints.append("The differential is not used: each sensor's own zero and span count, "
                             "unless the differential is newer.")
        if not q.has_span:
            hints.append(f"{q.name} is offset-only: enter a reference reading and press Set offset.")
        self.hint_lbl.setText("\n".join(hints))

    def _set_enabled(self):
        # linked: the logger answered and is followed. ready: also its clock is
        # right, which calibration needs; backup, export and restore do not.
        linked = self.link.connected and self.phase == "ready"
        ready = linked and self.clock_ok
        open_ = bool(self.live and self.live.open)
        busy = (bool(self.pending_step) or bool(self.live and self.live.running)
                or self.restore is not None or self.saving is not None
                or self.clearing is not None)
        q = self._q()
        self.clock_btn.setEnabled(self.link.connected and not busy
                                  and self.phase not in ("ask", "settime", "info2"))
        self.start_btn.setEnabled(ready and not open_)
        self.stop_btn.setEnabled(ready and open_ and not busy)
        self.discard_btn.setEnabled(ready and open_ and not busy)
        steps = ready and open_ and not busy and q is not None
        self.zero_btn.setEnabled(steps)
        self.span_btn.setEnabled(steps and bool(q and q.has_span))
        self.low_btn.setEnabled(steps and bool(q and q.has_diff))
        # The logger refuses a high point without a stored low point
        low_done = bool(q and (q.name in self.diff_low_time or self._has_points(q, "low")))
        self.high_btn.setEnabled(steps and bool(q and q.has_diff) and low_done)
        self.high_btn.setToolTip("" if low_done else "Do the low point first")
        self.manual_btn.setEnabled(ready and open_ and not busy)
        self.clear_btn.setEnabled(steps)
        self.clear_btn.setToolTip("Remove a stored zero, span or differential of this quantity"
                                  if open_ else "Start a session first")
        # A logger setting, not a calibration value: no session needed, but not
        # while a step is measuring (the logger refuses then).
        self.avg_spin.setEnabled(linked and self.avg_supported and not busy)
        self.export_btn.setEnabled(linked and not busy)
        self.backup_btn.setEnabled(linked and not busy)
        self.restore_btn.setEnabled(linked and not busy and not open_)
        self.start_btn.setEnabled(self.start_btn.isEnabled() and not busy)

    # =============================================================== helpers ==
    def _fill_table(self):
        rows = [(q, s) for q in self.snap.quantities for s in q.sensors]
        self.table.setRowCount(len(rows))
        for r, (q, s) in enumerate(rows):
            vals = [q.name, q.unit, str(s.sensor), _fmt(s.gain), _fmt(s.offset),
                    f"{s.flag}: {P.flag_text(s.flag, self._flag_scheme())}"] + [_fmt(s.points.get(k)) for k in P.POINT_KEYS]
            vals += [_fmt_date(t) for t in (s.times.get("zero"), s.times.get("span"),
                                            q.t_low, q.t_high)]
            for c, v in enumerate(vals):
                self.table.setItem(r, c, QTableWidgetItem(v))

    def _log(self, text: str):
        self.console.appendPlainText(text)

    def closeEvent(self, e):
        if not self._may_leave("close"):
            e.ignore()
            return
        self.link.close()
        super().closeEvent(e)
