"""CSV files on the PC: coefficient snapshots and the per-step log.

Both files are append-only, so a record is never rewritten. A header is written
when a file is new or empty. If an existing file has a different header (an older
version of this app), new rows go to a dated sibling file instead of mixing two
layouts in one file - the newest sibling with the current header, so it is one
new file per change of layout, not one per row.
"""
from __future__ import annotations

import csv
from datetime import datetime, timezone
from pathlib import Path
from typing import Iterable, Optional

from protocol import CalSnapshot, LoggerInfo, Step, flag_text, POINT_KEYS

CAL_FILE = "calibrations.csv"
STEP_FILE = "steps.csv"

CAL_COLUMNS = ["pc_utc", "logger_utc", "event", "logger_mac", "device", "firmware",
               "session_id", "quantity", "unit", "sensor", "gain", "offset", "flag",
               "flag_text", *POINT_KEYS,
               "zero_utc", "span_utc", "diff_low_utc", "diff_high_utc"]

STEP_COLUMNS = ["pc_utc", "logger_utc", "logger_mac", "session_id", "kind", "quantity",
                "sensor", "point", "reference", "ref_unit", "measured", "accepted",
                "manual", "code", "reason", "readings"]


def iso(ts: Optional[float]) -> str:
    """ISO 8601 UTC with a Z, or "" when there is no time."""
    if ts is None:
        return ""
    return datetime.fromtimestamp(ts, tz=timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def _cell(v) -> str:
    if v is None:
        return ""
    if isinstance(v, bool):
        return "1" if v else "0"
    if isinstance(v, float):
        return f"{v:.9g}"
    return str(v)


def _header(path: Path) -> Optional[list]:
    """A CSV file's first row, or None when the file is missing or empty."""
    if not path.exists() or path.stat().st_size == 0:
        return None
    with path.open(newline="", encoding="utf-8") as f:
        return next(csv.reader(f), [])


class Store:
    def __init__(self, folder: Path):
        self.folder = Path(folder)

    def _append(self, name: str, columns: list[str], rows: Iterable[dict]) -> Path:
        self.folder.mkdir(parents=True, exist_ok=True)
        path = self.folder / name
        if _header(path) not in (None, columns):
            # An older layout: carry on in the newest sibling that has this one,
            # and start a dated sibling only if none does.
            same = [p for p in sorted(self.folder.glob(f"{path.stem}_*{path.suffix}"))
                    if _header(p) == columns]
            if same:
                path = same[-1]
            else:
                stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
                path = self.folder / f"{path.stem}_{stamp}{path.suffix}"
        new = not path.exists() or path.stat().st_size == 0
        with path.open("a", newline="", encoding="utf-8") as f:
            w = csv.DictWriter(f, fieldnames=columns)
            if new:
                w.writeheader()
            for r in rows:
                w.writerow({k: _cell(r.get(k)) for k in columns})
        return path

    def write_snapshot(self, snap: CalSnapshot, info: LoggerInfo, session_id: str,
                       event: str, pc_time: Optional[float] = None) -> Path:
        """One row per quantity x sensor."""
        pc = iso(pc_time if pc_time is not None else datetime.now(timezone.utc).timestamp())
        rows = []
        for q in snap.quantities:
            for s in q.sensors:
                row = {"pc_utc": pc, "logger_utc": iso(snap.utc), "event": event,
                       "logger_mac": info.mac, "device": info.dev, "firmware": info.ver,
                       "session_id": session_id, "quantity": q.name, "unit": q.unit,
                       "sensor": s.sensor, "gain": s.gain, "offset": s.offset,
                       "flag": s.flag, "flag_text": flag_text(s.flag, info.flags)}
                row.update(s.points)
                row.update(zero_utc=iso(s.times.get("zero")), span_utc=iso(s.times.get("span")),
                           diff_low_utc=iso(q.t_low), diff_high_utc=iso(q.t_high))
                rows.append(row)
        return self._append(CAL_FILE, CAL_COLUMNS, rows)

    def write_step(self, step: Step, info: LoggerInfo, session_id: str, ref_unit: str,
                   pc_time: Optional[float] = None) -> Path:
        pc = iso(pc_time if pc_time is not None else datetime.now(timezone.utc).timestamp())
        row = {"pc_utc": pc, "logger_utc": iso(step.utc), "logger_mac": info.mac,
               "session_id": session_id, "kind": step.kind, "quantity": step.quantity,
               "sensor": step.sensor, "point": step.point, "reference": step.ref,
               "ref_unit": ref_unit, "measured": step.meas, "accepted": step.ok,
               "manual": step.manual, "code": step.code, "reason": step.err,
               "readings": step.readings}
        return self._append(STEP_FILE, STEP_COLUMNS, [row])
