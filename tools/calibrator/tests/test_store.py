import csv

import protocol as P
from store import CAL_COLUMNS, STEP_COLUMNS, Store, iso
from test_protocol import CAL, INFO, STEP


def _rows(path):
    with path.open(newline="", encoding="utf-8") as f:
        return list(csv.reader(f))


def _info():
    return P.LoggerInfo.from_payload(P.parse_line(INFO)[1])


def test_iso():
    assert iso(0) == "1970-01-01T00:00:00Z"
    assert iso(None) == ""


def test_snapshot_rows(tmp_path):
    snap = P.CalSnapshot.from_payload(P.parse_line(CAL)[1])
    path = Store(tmp_path / "out").write_snapshot(snap, _info(), "2026-10-15T09:00:00Z", "save",
                                                  pc_time=1791553050)
    rows = _rows(path)
    assert rows[0] == CAL_COLUMNS
    assert len(rows) == 1 + 2            # co2 has two sensors; pressure none in this fixture
    r = dict(zip(rows[0], rows[1]))
    assert r["quantity"] == "co2" and r["sensor"] == "0" and r["event"] == "save"
    assert r["gain"] == "1.00437" and r["flag_text"] == "two-point"
    assert r["logger_mac"] == "38:44:BE:CB:A2:A0"
    assert r["logger_utc"].endswith("Z") and r["pc_utc"].endswith("Z")
    assert dict(zip(rows[0], rows[2]))["ref_zero"] == ""      # NaN on the logger -> empty


def test_header_written_once(tmp_path):
    snap = P.CalSnapshot.from_payload(P.parse_line(CAL)[1])
    s = Store(tmp_path)
    s.write_snapshot(snap, _info(), "a", "export")
    path = s.write_snapshot(snap, _info(), "b", "save")
    rows = _rows(path)
    assert rows.count(CAL_COLUMNS) == 1 and len(rows) == 1 + 4


def test_step_row(tmp_path):
    st = P.Step.from_payload(P.parse_line(STEP)[1])
    path = Store(tmp_path).write_step(st, _info(), "sess", "ppm")
    rows = _rows(path)
    assert rows[0] == STEP_COLUMNS
    r = dict(zip(rows[0], rows[1]))
    assert r["kind"] == "span" and r["sensor"] == "1" and r["accepted"] == "0"
    assert r["code"] == "2" and "10 s" in r["reason"] and r["point"] == ""


def test_foreign_header_goes_to_new_file(tmp_path):
    (tmp_path / "steps.csv").write_text("something,else\n1,2\n", encoding="utf-8")
    st = P.Step.from_payload(P.parse_line(STEP)[1])
    path = Store(tmp_path).write_step(st, _info(), "sess", "ppm")
    assert path.name != "steps.csv" and path.name.startswith("steps_")
    assert (tmp_path / "steps.csv").read_text(encoding="utf-8").startswith("something,else")

def test_rows_after_a_layout_change_share_one_file(tmp_path):
    # One new file per change of layout, not one per row.
    (tmp_path / "steps.csv").write_text("something,else\n1,2\n", encoding="utf-8")
    st = P.Step.from_payload(P.parse_line(STEP)[1])
    s = Store(tmp_path)
    first = s.write_step(st, _info(), "sess", "ppm")
    older = first.with_name("steps_20200101T000000Z.csv")     # as if written another second
    first.rename(older)
    second = s.write_step(st, _info(), "sess", "ppm")
    assert second == older
    rows = _rows(older)
    assert rows[0] == STEP_COLUMNS and len(rows) == 3
    assert sorted(p.name for p in tmp_path.glob("steps_*.csv")) == [older.name]


def test_snapshot_flag_text_follows_the_loggers_scheme(tmp_path):
    snap = P.CalSnapshot.from_payload(P.parse_line(CAL)[1])
    info = _info()
    info.flags = 2
    path = Store(tmp_path).write_snapshot(snap, info, "s", "save")
    r = dict(zip(*_rows(path)[:2]))
    assert r["flag"] == "0" and r["flag_text"] == "raw (uncalibrated)"


def test_snapshot_has_the_dates(tmp_path):
    p = P.parse_line(CAL)[1]
    q = next(q for q in p["q"] if q["name"] == "co2")
    q["t_low"] = 1797590820
    q["s"][0]["t_zero"] = 1797580800
    path = Store(tmp_path).write_snapshot(P.CalSnapshot.from_payload(p), _info(), "s", "save")
    r = dict(zip(*_rows(path)[:2]))
    assert r["zero_utc"] == iso(1797580800) and r["diff_low_utc"] == iso(1797590820)
    assert r["span_utc"] == "" and r["diff_high_utc"] == ""
