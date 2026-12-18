"""Live figure: one quantity over time, with calibration events marked.

x is wall-clock time (PC clock), y the quantity in its own unit. Each sensor has
a raw line (wide, pale) and a calibrated line (dashed, on top); the readings
a calibration step averages are drawn as markers on the same axes. When a step
is sent, a vertical line marks it and the measurement window is shaded until the
result comes back, which is then written next to it - so the effect of a
calibration is visible in place, before and after.

Every quantity keeps its own history, from the moment of connecting: readings of
all of them come in together (calstat/all), and switching quantity only changes
which history is shown.
"""
from __future__ import annotations

import math
import statistics
import time
from collections import deque
from typing import Optional

import pyqtgraph as pg
from PySide6.QtCore import Qt

SENSOR_COLOURS = ["#1f77b4", "#d62728"]   # sensor 0, sensor 1
# Raw is drawn wide and pale, calibrated narrow, dashed and in full colour on
# top of it. An uncalibrated sensor (and the sensor the other one follows after
# a differential calibration, when it has no points of its own) has
# calibrated == raw: the dashes
# then run along the middle of the pale band instead of vanishing behind it.
RAW_ALPHA = 90             # of 255
RAW_WIDTH = 4
CAL_WIDTH = 1.6
KINDS = ("raw", "cal", "smp")


def _ok(v) -> bool:
    return v is not None and not (isinstance(v, float) and math.isnan(v))


class _Series:
    def __init__(self, maxlen: int):
        self.t: deque = deque(maxlen=maxlen)
        self.v: deque = deque(maxlen=maxlen)

    def add(self, t: float, v: float):
        self.t.append(t)
        self.v.append(v)


class _History:
    """Everything recorded for one quantity: its lines and its event marks."""

    def __init__(self):
        self.series: dict[tuple, _Series] = {}    # (kind, sensor) -> series
        self.events: list = []                     # graphics items

    def add(self, kind: str, sensor: int, t: float, v: float, maxlen: int):
        self.series.setdefault((kind, sensor), _Series(maxlen)).add(t, v)

    def get(self, kind: str, sensor: int) -> Optional[_Series]:
        return self.series.get((kind, sensor))


class LivePlot(pg.PlotWidget):
    MAX_POINTS = 20000           # per line: over 5 h at one reading a second

    def __init__(self, parent=None):
        super().__init__(parent, axisItems={"bottom": pg.DateAxisItem()})
        self.setBackground("w")
        self.showGrid(x=True, y=True, alpha=0.25)
        self.addLegend(offset=(10, 10))
        self.window_s = 600
        self.follow = True
        self.show_raw = True
        self.show_cal = True
        self.quantity = ""
        self.unit = ""
        self._hist: dict[str, _History] = {}
        self._curves: dict[tuple, pg.PlotDataItem] = {}
        self._pending: Optional[dict] = None
        # Stop following the moment the user pans or zooms, so the view they
        # chose is not snatched back on the next reading.
        self.getViewBox().sigRangeChangedManually.connect(lambda *_: self.set_follow(False))

    # ------------------------------------------------------------ data in --
    def set_quantity(self, name: str, unit: str):
        """Show this quantity's history. Nothing is thrown away."""
        if name != self.quantity:
            for item in self._h(self.quantity).events:
                item.setVisible(False)
            for item in self._h(name).events:
                item.setVisible(True)
            self.quantity = name
            self.enableAutoRange(axis="y")
        self.unit = unit
        self.setLabel("left", name, units=None if not unit else unit)
        self._redraw()

    def clear_data(self):
        """Forget the shown quantity's history (the others are kept)."""
        h = self._hist.pop(self.quantity, None)
        if h:
            for item in h.events:
                self.removeItem(item)
            if self._pending and self._pending["history"] is h:
                self._pending = None
        self._redraw()

    def add_live(self, sensor: int, raw, cal, t: Optional[float] = None,
                 quantity: Optional[str] = None, redraw: bool = True):
        t = time.time() if t is None else t
        h = self._h(quantity or self.quantity)
        if _ok(raw):
            h.add("raw", sensor, t, raw, self.MAX_POINTS)
        if _ok(cal):
            h.add("cal", sensor, t, cal, self.MAX_POINTS)
        if redraw:
            self.refresh(quantity)

    def add_sample(self, sensor: int, value, t: Optional[float] = None,
                   quantity: Optional[str] = None):
        if not _ok(value):
            return
        t = time.time() if t is None else t
        self._h(quantity or self.quantity).add("smp", sensor, t, value, self.MAX_POINTS)
        self.refresh(quantity)

    def refresh(self, quantity: Optional[str] = None):
        """Redraw, if the quantity that changed is the one shown."""
        if quantity is None or quantity == self.quantity:
            self._redraw()

    # ------------------------------------------------------------- events --
    def mark_sent(self, label: str, t: Optional[float] = None):
        """A step was sent: vertical line plus a shaded region that grows until
        mark_result() closes it."""
        t = time.time() if t is None else t
        line = pg.InfiniteLine(pos=t, angle=90, movable=False,
                               pen=pg.mkPen("#555", style=Qt.DashLine),
                               label=label, labelOpts={"position": 0.95, "color": "#333",
                                                       "fill": (255, 255, 255, 200)})
        region = pg.LinearRegionItem(values=(t, t + 0.1), movable=False,
                                     brush=pg.mkBrush(255, 200, 0, 50))
        region.setZValue(-10)
        self.addItem(line)
        self.addItem(region)
        h = self._h(self.quantity)
        h.events += [line, region]
        self._pending = {"t0": t, "region": region, "history": h}

    def mark_result(self, text: str, ok: bool, t: Optional[float] = None):
        t = time.time() if t is None else t
        if self._pending:
            self._pending["region"].setRegion((self._pending["t0"], t))
            self._pending["region"].setBrush(pg.mkBrush(0, 160, 0, 40) if ok else pg.mkBrush(220, 0, 0, 40))
            self._pending = None
        y = self._latest_y()
        label = pg.TextItem(text, color="#060" if ok else "#a00", anchor=(0, 1),
                            fill=pg.mkBrush(255, 255, 255, 210))
        label.setPos(t, y if y is not None else 0)
        self.addItem(label)
        self._h(self.quantity).events.append(label)

    def tick(self):
        """Grow the shaded region of a step that is still measuring."""
        if self._pending:
            self._pending["region"].setRegion((self._pending["t0"], time.time()))
        if self.follow:
            now = time.time()
            self.setXRange(now - self.window_s, now + 5, padding=0)

    # --------------------------------------------------------------- view --
    def set_follow(self, on: bool):
        self.follow = on
        if on:
            self.enableAutoRange(axis="y")
            self.tick()

    def set_window(self, seconds: int):
        self.window_s = seconds
        self.set_follow(True)

    def set_visible(self, raw: bool, cal: bool):
        self.show_raw, self.show_cal = raw, cal
        self._redraw()

    def stability(self, sensor: int, seconds: float = 10.0) -> Optional[float]:
        """Standard deviation of the shown quantity's raw readings over the last
        few seconds."""
        s = self._h(self.quantity).get("raw", sensor)
        if not s or len(s.t) < 3:
            return None
        cutoff = time.time() - seconds
        vals = [v for t, v in zip(s.t, s.v) if t >= cutoff]
        return statistics.stdev(vals) if len(vals) >= 3 else None

    def points(self, quantity: str, kind: str, sensor: int) -> int:
        s = self._hist.get(quantity)
        s = s.get(kind, sensor) if s else None
        return len(s.t) if s else 0

    # ----------------------------------------------------------- internals --
    def _h(self, quantity: str) -> _History:
        return self._hist.setdefault(quantity, _History())

    def _latest_y(self):
        h = self._h(self.quantity)
        for kind in ("cal", "raw"):
            for (k, _), s in h.series.items():
                if k == kind and s.v:
                    return s.v[-1]
        return None

    def _curve(self, kind: str, sensor: int) -> pg.PlotDataItem:
        c = self._curves.get((kind, sensor))
        if c is not None:
            return c
        colour = SENSOR_COLOURS[sensor % len(SENSOR_COLOURS)]
        if kind == "raw":
            pale = pg.mkColor(colour)
            pale.setAlpha(RAW_ALPHA)
            c = self.plot([], [], pen=pg.mkPen(pale, width=RAW_WIDTH), name=f"s{sensor} raw")
            c.setZValue(0)
        elif kind == "cal":
            c = self.plot([], [], pen=pg.mkPen(colour, width=CAL_WIDTH, style=Qt.DashLine),
                          name=f"s{sensor} calibrated")
            c.setZValue(1)
        else:
            c = self.plot([], [], pen=None, symbol="o", symbolSize=6, symbolBrush=colour,
                          symbolPen=None, name=f"s{sensor} cal. readings")
            c.setZValue(2)
        self._curves[(kind, sensor)] = c
        return c

    def _redraw(self):
        h = self._h(self.quantity)
        for kind, sensor in h.series:
            self._curve(kind, sensor)
        visible = {"raw": self.show_raw, "cal": self.show_cal, "smp": True}
        for (kind, sensor), c in self._curves.items():
            s = h.get(kind, sensor)
            if s:
                c.setData(list(s.t), list(s.v))
            else:
                c.setData([], [])
            c.setVisible(visible[kind] and s is not None)
