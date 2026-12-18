"""Calibration backups: save the logger's stored points to a file, and turn a
backup back into the commands that restore it.

What is backed up is the set of STORED POINTS (reference and sensor reading for
zero, span and the differential low/high) and their dates, not the gain and offset. The logger
derives gain, offset and flag from the points every time it uses them, so
restoring the points restores the coefficients exactly - and the same backup
stays valid across firmware that changes how coefficients are derived.

A backup is the logger's own '@cal' reply, kept verbatim, plus who it came from:

    {"format": "datalogger-calibration-backup", "version": 1,
     "created_pc_utc": "...", "logger": {...'@info'...}, "cal": {...'@cal'...}}
"""
from __future__ import annotations

import json
import math
import re
from dataclasses import dataclass, field
from pathlib import Path
from typing import Optional

from protocol import CalSnapshot, LoggerInfo, POINT_KEYS, Quantity, date_value
from store import iso

FORMAT = "datalogger-calibration-backup"
VERSION = 1


def make_backup(cal_payload: dict, info: LoggerInfo, pc_time: float) -> dict:
    return {
        "format": FORMAT,
        "version": VERSION,
        "created_pc_utc": iso(pc_time),
        "logger": {"dev": info.dev, "mac": info.mac, "board": info.board,
                   "ver": info.ver, "utc": info.utc, "clock": info.clock},
        "cal": cal_payload,
    }


def backup_filename(info: LoggerInfo, pc_time: float) -> str:
    dev = re.sub(r"[^A-Za-z0-9_-]+", "-", info.dev).strip("-") or "logger"
    mac = info.mac.replace(":", "")
    stamp = iso(pc_time).replace("-", "").replace(":", "")
    return f"calbackup_{dev}_{mac}_{stamp}.json"


def save_backup(path: Path, doc: dict) -> Path:
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(doc, indent=1), encoding="utf-8")
    return path


@dataclass
class Backup:
    doc: dict
    logger: dict
    snap: CalSnapshot

    @property
    def mac(self) -> str:
        return self.logger.get("mac", "")


def load_backup(path: Path) -> Backup:
    try:
        doc = json.loads(Path(path).read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as e:
        raise ValueError(f"Could not read {Path(path).name}: {e}") from e
    if not isinstance(doc, dict) or doc.get("format") != FORMAT:
        raise ValueError(f"{Path(path).name} is not a calibration backup")
    if doc.get("version") != VERSION:
        raise ValueError(f"{Path(path).name} is backup version {doc.get('version')}, "
                         f"this app reads version {VERSION}")
    return Backup(doc=doc, logger=doc.get("logger", {}),
                  snap=CalSnapshot.from_payload(doc.get("cal", {})))


def stored_name(key: str, quantity: str, sensor: int) -> str:
    """POINT_KEYS entry ('sen_diff') -> the logger's stored name ('sen_co2_1_diff')."""
    kind, point = key.split("_", 1)
    return f"{kind}_{quantity}_{sensor}_{point}"


@dataclass
class RestorePlan:
    puts: list[tuple[str, Optional[float]]] = field(default_factory=list)
    skipped: list[str] = field(default_factory=list)

    @property
    def values(self) -> int:
        return sum(1 for n, v in self.puts if v is not None and not n.startswith("time_"))

    @property
    def clears(self) -> int:
        return sum(1 for _, v in self.puts if v is None)


def plan_restore(backup: CalSnapshot, current: CalSnapshot) -> RestorePlan:
    """Every stored point of every quantity and sensor that exists on BOTH sides
    is written exactly as backed up, including empty points, which are cleared.
    Quantities or sensors the logger does not have are skipped and reported;
    ones the backup does not mention are left untouched.

    The dates go last, because the logger drops a point's date when its value is
    written. A backup without dates leaves the points without one."""
    plan = RestorePlan()
    for q in backup.quantities:
        cq = current.quantity(q.name)
        if cq is None:
            plan.skipped.append(f"{q.name} (not on this logger)")
            continue
        for s in q.sensors:
            if s.sensor >= cq.count:
                plan.skipped.append(f"{q.name} sensor {s.sensor} (logger has {cq.count})")
                continue
            for key in POINT_KEYS:
                plan.puts.append((stored_name(key, q.name, s.sensor), s.points.get(key)))
        if cq.dated:
            plan.puts += [(n, date_value(t)) for n, t in _dates(q, cq.count).items() if t]
    return plan


def _dates(q: Quantity, count: int) -> dict[str, Optional[int]]:
    """The stored names of a quantity's dates -> epoch seconds."""
    out = {f"time_{q.name}_{s.sensor}_{k}": s.times.get(k)
           for s in q.sensors if s.sensor < count for k in ("zero", "span")}
    if count >= 2:
        out[f"time_{q.name}_0_diff"] = q.t_low
        out[f"time_{q.name}_1_diff"] = q.t_high
    return out


def _same(a: Optional[float], b: Optional[float]) -> bool:
    if a is None or b is None:
        return a is None and b is None
    return math.isclose(a, b, rel_tol=1e-5, abs_tol=1e-6)


def compare(backup: CalSnapshot, current: CalSnapshot) -> list[str]:
    """Points that differ between a backup and the logger, as readable lines.
    Only covers what plan_restore() would have written."""
    out = []
    for q in backup.quantities:
        cq = current.quantity(q.name)
        if cq is None:
            continue
        for s in q.sensors:
            if s.sensor >= len(cq.sensors):
                continue
            cs = cq.sensors[s.sensor]
            for key in POINT_KEYS:
                a, b = s.points.get(key), cs.points.get(key)
                if not _same(a, b):
                    out.append(f"{stored_name(key, q.name, s.sensor)}: backup {a}, logger {b}")
        if cq.dated:
            now = _dates(cq, cq.count)
            out += [f"{n}: backup {iso(t)}, logger {iso(now.get(n)) or 'no date'}"
                    for n, t in _dates(q, cq.count).items() if t and t != now.get(n)]
    return out
