"""Live figure: the selected quantity over time, with calibration events marked.

x is wall-clock time (PC clock), y the quantity in its own unit. Each sensor has
a raw line (solid) and a calibrated line (dashed); the ten readings a calibration
step averages are drawn as markers on the same axes. When a step is sent, a
vertical line marks it and the measurement window is shaded until the result
comes back, which is then written next to it - so the effect of a calibration is
visible in place, before and after.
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


def _ok(v) -> bool:
    return v is not None and not (isinstance(v, float) and math.isnan(v))


class _Series:
    def __init__(self, maxlen: int):
        self.t: deque = deque(maxlen=maxlen)
        self.v: deque = deque(maxlen=maxlen)

    def add(self, t: float, v: float):
        self.t.append(t)
        self.v.append(v)

    def clear(self):
        self.t.clear()
        self.v.clear()


class LivePlot(pg.PlotWidget):
    MAX_POINTS = 20000

    def __init__(self, parent=None):
        super().__init__(parent, axisItems={"bottom": pg.DateAxisItem()})
        self.setBackground("w")
        self.showGrid(x=True, y=True, alpha=0.25)
        self.addLegend(offset=(10, 10))
        self.window_s = 600
        self.follow = True
        self.show_raw = True
        self.show_cal = True
        self._raw: dict[int, _Series] = {}
        self._cal: dict[int, _Series] = {}
        self._smp: dict[int, _Series] = {}
        self._curves: dict[tuple, pg.PlotDataItem] = {}
        self._events: list = []          # graphics items to remove on clear()
        self._pending: Optional[dict] = None
        self.unit = ""
        # Stop following the moment the user pans or zooms, so the view they
        # chose is not snatched back on the next reading.
        self.getViewBox().sigRangeChangedManually.connect(lambda *_: self.set_follow(False))

    # ------------------------------------------------------------ data in --
    def set_quantity(self, name: str, unit: str):
        self.clear_data()
        self.unit = unit
        self.setLabel("left", name, units=None if not unit else unit)

    def clear_data(self):
        for d in (self._raw, self._cal, self._smp):
            for s in d.values():
                s.clear()
        for item in self._events:
            self.removeItem(item)
        self._events.clear()
        self._pending = None
        self._redraw()

    def add_live(self, sensor: int, raw, cal, t: Optional[float] = None):
        t = time.time() if t is None else t
        if _ok(raw):
            self._raw.setdefault(sensor, _Series(self.MAX_POINTS)).add(t, raw)
        if _ok(cal):
            self._cal.setdefault(sensor, _Series(self.MAX_POINTS)).add(t, cal)
        self._redraw()

    def add_sample(self, sensor: int, value, t: Optional[float] = None):
        if not _ok(value):
            return
        t = time.time() if t is None else t
        self._smp.setdefault(sensor, _Series(self.MAX_POINTS)).add(t, value)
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
        self._events += [line, region]
        self._pending = {"t0": t, "region": region}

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
        self._events.append(label)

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
        """Standard deviation of the raw readings over the last few seconds."""
        s = self._raw.get(sensor)
        if not s or len(s.t) < 3:
            return None
        cutoff = time.time() - seconds
        vals = [v for t, v in zip(s.t, s.v) if t >= cutoff]
        return statistics.stdev(vals) if len(vals) >= 3 else None

    # ----------------------------------------------------------- internals --
    def _latest_y(self):
        for d in (self._cal, self._raw):
            for s in d.values():
                if s.v:
                    return s.v[-1]
        return None

    def _curve(self, key, **style) -> pg.PlotDataItem:
        c = self._curves.get(key)
        if c is None:
            c = self.plot([], [], **style)
            self._curves[key] = c
        return c

    def _redraw(self):
        for sensor, s in self._raw.items():
            colour = SENSOR_COLOURS[sensor % len(SENSOR_COLOURS)]
            c = self._curve(("raw", sensor), pen=pg.mkPen(colour, width=1.5), name=f"s{sensor} raw")
            c.setData(list(s.t), list(s.v))
            c.setVisible(self.show_raw)
        for sensor, s in self._cal.items():
            colour = SENSOR_COLOURS[sensor % len(SENSOR_COLOURS)]
            c = self._curve(("cal", sensor), pen=pg.mkPen(colour, width=1.5, style=Qt.DashLine),
                            name=f"s{sensor} calibrated")
            c.setData(list(s.t), list(s.v))
            c.setVisible(self.show_cal)
        for sensor, s in self._smp.items():
            colour = SENSOR_COLOURS[sensor % len(SENSOR_COLOURS)]
            c = self._curve(("smp", sensor), pen=None, symbol="o", symbolSize=6,
                            symbolBrush=colour, symbolPen=None, name=f"s{sensor} cal. readings")
            c.setData(list(s.t), list(s.v))
