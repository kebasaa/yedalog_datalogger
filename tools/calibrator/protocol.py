"""The logger's serial calibration protocol, with no Qt in it.

The logger answers the calibration commands with single lines of the form

    @<type> <JSON object>

(see DlAt in src/dl_webui.h). Everything else on the console - [ap] heartbeats,
[dbg] lines, GPS chatter, human-readable messages - is ignored by parse_line().
Commands are plain text lines, parameters separated by "/", e.g. cal/zero/co2/1/0.
"""
from __future__ import annotations

import json
import re
from dataclasses import dataclass, field
from datetime import datetime, timezone
from typing import Optional

# An '@' line can arrive glued to the tail of another line when the USB console
# interleaves output, so it is searched for rather than anchored to the start.
_AT_LINE = re.compile(r"@(info|cal|live|sample|step|put) (\{.*\})\s*$")

# How a value was calibrated. Firmware that reports "flags": 2 in calinfo uses a
# bit set: 1 one point (an offset), 2 two points (a line), 4 through the other
# sensor's diff points. Older firmware used -1..4 (FLAG_TEXT_OLD).
FLAG_TEXT = {
    -1: "no reading",
    0: "raw (uncalibrated)",
    1: "own zero or span: offset",
    2: "own zero and span: line",
    5: "follows the other sensor: one diff point (offset)",
    6: "follows the other sensor: diff low and high (line)",
}
FLAG_TEXT_OLD = {
    -1: "raw (uncalibrated)",
    0: "two-point",
    1: "differential + absolute offset",
    2: "differential only",
    3: "differential offset",
    4: "single-point offset",
}

# Accepted results: 0, and 4 (a late differential high point still yields an
# offset). Mirrors dl_at_step() in the firmware.
STEP_OK_CODES = (0, 4)

# The wait the firmware enforces between a zero and its span, and between a
# differential low and high point (lib/Calibration/Calibration.cpp), used to show
# hints before a step is rejected. There is no upper limit; firmware before
# 18 December 2026 had one (2 h and 10 min) and says so when it rejects a step.
SPAN_MIN_S = 10
DIFF_HIGH_MIN_S = 10
OLD_POINT_S = 7200         # the app asks before building on a zero or low point older than this


def flag_text(flag: int, scheme: int = 2) -> str:
    """What a calibration flag means; scheme is LoggerInfo.flags (1: older firmware)."""
    return (FLAG_TEXT if scheme >= 2 else FLAG_TEXT_OLD).get(flag, f"flag {flag}")


def parse_line(line: str) -> Optional[tuple[str, dict]]:
    """Return (type, payload) for an '@' line, or None for anything else."""
    m = _AT_LINE.search(line)
    if not m:
        return None
    try:
        payload = json.loads(m.group(2))
    except json.JSONDecodeError:
        return None
    if not isinstance(payload, dict):
        return None
    return m.group(1), payload


# --------------------------------------------------------------- data shapes --

@dataclass
class LoggerInfo:
    dev: str
    ver: str
    board: str
    mac: str
    utc: Optional[int]
    clock: str
    avg: Optional[int] = None         # seconds a step averages; None: firmware without calavg
    flags: int = 1                    # calibration flag scheme (see FLAG_TEXT); 1: older firmware

    @classmethod
    def from_payload(cls, p: dict) -> "LoggerInfo":
        return cls(dev=p.get("dev", ""), ver=p.get("ver", ""), board=p.get("board", ""),
                   mac=p.get("mac", ""), utc=p.get("utc"), clock=p.get("clock", ""),
                   avg=p.get("avg"), flags=int(p.get("flags", 1)))


POINT_KEYS = ("ref_zero", "sen_zero", "ref_span", "sen_span", "ref_diff", "sen_diff")


@dataclass
class SensorCal:
    sensor: int
    gain: Optional[float]
    offset: Optional[float]
    flag: int
    points: dict[str, Optional[float]] = field(default_factory=dict)
    # When the zero and the span were measured, epoch seconds (None: no date)
    times: dict[str, Optional[int]] = field(default_factory=dict)


@dataclass
class Quantity:
    name: str
    unit: str
    zero_unit: str
    span_unit: str
    modes: list[str]
    count: int
    sensors: list[SensorCal] = field(default_factory=list)
    t_low: Optional[int] = None       # when the differential points were measured
    t_high: Optional[int] = None
    dated: bool = False               # the firmware stores dates (December 2026 and later)

    @property
    def has_span(self) -> bool:
        return "span" in self.modes

    @property
    def has_diff(self) -> bool:
        return "diff" in self.modes and self.count >= 2


@dataclass
class CalSnapshot:
    open: bool
    pending: int
    utc: Optional[int]
    quantities: list[Quantity]

    @classmethod
    def from_payload(cls, p: dict) -> "CalSnapshot":
        qs = []
        for q in p.get("q", []):
            sensors = []
            for i, s in enumerate(q.get("s", [])):
                sensors.append(SensorCal(
                    sensor=i, gain=s.get("gain"), offset=s.get("offset"),
                    flag=int(s.get("flag", -1)),
                    points={k: s.get(k) for k in POINT_KEYS},
                    times={k: s.get(f"t_{k}") for k in ("zero", "span")}))
            qs.append(Quantity(name=q.get("name", ""), unit=q.get("unit", ""),
                               zero_unit=q.get("zu", ""), span_unit=q.get("su", ""),
                               modes=list(q.get("modes", [])), count=int(q.get("n", 0)),
                               sensors=sensors, t_low=q.get("t_low"),
                               t_high=q.get("t_high"), dated="t_low" in q))
        return cls(open=bool(p.get("open")), pending=int(p.get("pending", 0)),
                   utc=p.get("utc"), quantities=qs)

    def quantity(self, name: str) -> Optional[Quantity]:
        return next((q for q in self.quantities if q.name == name), None)


@dataclass
class LiveReading:
    sensor: int
    raw: Optional[float]
    cal: Optional[float]
    flag: int
    quantity: Optional[str] = None


@dataclass
class Live:
    open: bool
    pending: int
    running: bool
    quantity: Optional[str]           # the logger's selected quantity (cal_select)
    unit: str
    utc: Optional[int]
    readings: list[LiveReading]
    all: bool = False                 # readings of every quantity (calstat/all)

    @classmethod
    def from_payload(cls, p: dict) -> "Live":
        # calstat/all names the quantity of each reading. Plain calstat, and
        # firmware that predates "all" (it answers calstat/all like calstat),
        # gives the selected quantity only.
        sel = p.get("q")
        return cls(open=bool(p.get("open")), pending=int(p.get("pending", 0)),
                   running=bool(p.get("running")), quantity=sel,
                   unit=p.get("unit", ""), utc=p.get("utc"),
                   readings=[LiveReading(sensor=int(v.get("s", 0)), raw=v.get("raw"),
                                         cal=v.get("cal"), flag=int(v.get("flag", -1)),
                                         quantity=v.get("q", sel))
                             for v in p.get("v", [])],
                   all=bool(p.get("all")))

    def of(self, quantity: Optional[str]) -> list[LiveReading]:
        return [r for r in self.readings if r.quantity == quantity]


@dataclass
class Step:
    kind: str                 # zero | span | diff
    quantity: str
    sensor: int
    point: Optional[str]      # low | high for diff
    ref: Optional[float]
    meas: Optional[float]
    ok: bool
    code: int
    err: str
    manual: bool
    utc: Optional[int]
    readings: Optional[int] = None    # one-second readings averaged (0 by hand; None: older firmware)

    @classmethod
    def from_payload(cls, p: dict) -> "Step":
        return cls(kind=p.get("kind", ""), quantity=p.get("q", ""), sensor=int(p.get("s", 0)),
                   point=p.get("point"), ref=p.get("ref"), meas=p.get("meas"),
                   ok=bool(p.get("ok")), code=int(p.get("code", 0)), err=p.get("err", ""),
                   manual=bool(p.get("manual")), utc=p.get("utc"), readings=p.get("n"))


@dataclass
class Sample:
    quantity: str
    sensor: int
    index: int
    value: Optional[float]
    total: Optional[int] = None       # readings in this step (None: older firmware, 10)

    @classmethod
    def from_payload(cls, p: dict) -> "Sample":
        return cls(quantity=p.get("q", ""), sensor=int(p.get("s", 0)),
                   index=int(p.get("i", 0)), value=p.get("v"), total=p.get("n"))


# ------------------------------------------------------------------ commands --

def _num(v: float) -> str:
    """A number the firmware's strtof() reads back exactly enough."""
    text = f"{v:.10g}"
    if text in ("nan", "inf", "-inf"):
        raise ValueError(f"not a usable number: {v}")
    return text


def cmd_settime(when: datetime) -> str:
    """settime/Y/M/D/h/m/s in UTC. Naive datetimes are taken to be UTC."""
    if when.tzinfo is not None:
        when = when.astimezone(timezone.utc)
    return f"settime/{when.year}/{when.month}/{when.day}/{when.hour}/{when.minute}/{when.second}"


def cmd_select(quantity: str, sensor: int = 0) -> str:
    return f"cal_select/{quantity}/{sensor}"


def cmd_zero(quantity: str, sensor: int, ref: float) -> str:
    return f"cal/zero/{quantity}/{sensor}/{_num(ref)}"


def cmd_span(quantity: str, sensor: int, ref: float) -> str:
    return f"cal/span/{quantity}/{sensor}/{_num(ref)}"


def cmd_diff(quantity: str, point: str) -> str:
    if point not in ("low", "high"):
        raise ValueError("point must be low or high")
    return f"cal/diff/{quantity}/{point}"


def cmd_put(name: str, value: Optional[float]) -> str:
    """Write one stored value by name; None clears it ("nan" on the logger)."""
    if not re.fullmatch(r"[A-Za-z0-9_]+", name):
        raise ValueError(f"not a stored value name: {name!r}")
    return f"calput/{name}/{'nan' if value is None else _num(value)}"


# The logger stores a point's date as time_<quantity>_<sensor>_<zero|span|diff>, in
# minutes since 2020. A differential point covers both sensors, so there the
# sensor number says which point: 0 the low one, 1 the high one.
TIME_BASE = 1577836800


def date_value(epoch: float) -> int:
    """An epoch time as the number calput takes for a time_ value."""
    return int(epoch - TIME_BASE) // 60


AVG_MIN_S, AVG_MAX_S, AVG_DEFAULT_S = 5, 300, 10   # calavg limits, as in the firmware


def cmd_avg(seconds: int) -> str:
    """How long each calibration step averages, one reading a second."""
    seconds = int(seconds)
    if not AVG_MIN_S <= seconds <= AVG_MAX_S:
        raise ValueError(f"averaging takes {AVG_MIN_S}..{AVG_MAX_S} s")
    return f"calavg/{seconds}"


def cmd_set(kind: str, quantity: str, sensor: int, ref: float, measured: float) -> str:
    if kind not in ("zero", "span"):
        raise ValueError("kind must be zero or span")
    return f"set/{kind}/{quantity}/{sensor}/{_num(ref)}/{_num(measured)}"


CMD_INFO = "calinfo"
CMD_CAL = "caljson"
CMD_LIVE = "calstat/all"      # older firmware ignores "/all" and answers like calstat
CMD_START = "cal_start"
CMD_STOP = "cal_stop"
CMD_DISCARD = "cal_discard"


def is_message_line(line: str) -> bool:
    """A human-readable message from the logger, as opposed to an '@' line or
    one of its tagged background lines ([ap], [dbg], [smp], ...)."""
    t = line.strip()
    return bool(t) and not t.startswith("@") and not t.startswith("[")
