import json

import pytest

import protocol as P
from backup import (FORMAT, backup_filename, compare, load_backup, make_backup,
                    plan_restore, save_backup, stored_name)
from test_protocol import CAL, INFO


def _info():
    return P.LoggerInfo.from_payload(P.parse_line(INFO)[1])


def _cal_payload():
    return P.parse_line(CAL)[1]


def test_round_trip(tmp_path):
    doc = make_backup(_cal_payload(), _info(), 1791553050)
    path = save_backup(tmp_path / backup_filename(_info(), 1791553050), doc)
    assert path.name.startswith("calbackup_DL-01_3844BECBA2A0_") and path.suffix == ".json"
    b = load_backup(path)
    assert b.mac == "38:44:BE:CB:A2:A0"
    assert b.snap.quantity("co2").sensors[0].points["sen_span"] == pytest.approx(410.5)


def test_rejects_other_files(tmp_path):
    p = tmp_path / "x.json"
    p.write_text(json.dumps({"format": "something"}), encoding="utf-8")
    with pytest.raises(ValueError, match="not a calibration backup"):
        load_backup(p)
    p.write_text(json.dumps({"format": FORMAT, "version": 99}), encoding="utf-8")
    with pytest.raises(ValueError, match="version"):
        load_backup(p)
    p.write_text("{ not json", encoding="utf-8")
    with pytest.raises(ValueError, match="Could not read"):
        load_backup(p)


def test_stored_name():
    assert stored_name("sen_diff", "co2", 1) == "sen_co2_1_diff"
    assert stored_name("ref_zero", "h2o", 0) == "ref_h2o_0_zero"


def test_plan_writes_every_point_including_clears():
    snap = P.CalSnapshot.from_payload(_cal_payload())
    plan = plan_restore(snap, snap)
    names = [n for n, _ in plan.puts]
    assert len(plan.puts) == 2 * 6                    # co2: two sensors x six points
    assert "sen_co2_0_span" in names and "ref_co2_1_diff" in names
    assert dict(plan.puts)["sen_co2_0_span"] == pytest.approx(410.5)
    assert dict(plan.puts)["ref_co2_1_zero"] is None  # empty in the backup -> cleared
    assert plan.values == 4 and plan.clears == 8
    assert all(P.cmd_put(n, v).startswith("calput/") for n, v in plan.puts)


def test_plan_skips_what_the_logger_lacks():
    backup = P.CalSnapshot.from_payload(_cal_payload())
    current = P.CalSnapshot.from_payload(_cal_payload())
    current.quantities = [q for q in current.quantities if q.name != "co2"]
    plan = plan_restore(backup, current)
    assert plan.puts == [] and plan.skipped == ["co2 (not on this logger)"]

    current = P.CalSnapshot.from_payload(_cal_payload())
    current.quantity("co2").count = 1
    plan = plan_restore(backup, current)
    assert len(plan.puts) == 6 and "co2 sensor 1 (logger has 1)" in plan.skipped


def test_compare():
    a = P.CalSnapshot.from_payload(_cal_payload())
    b = P.CalSnapshot.from_payload(_cal_payload())
    assert compare(a, b) == []
    b.quantity("co2").sensors[0].points["sen_span"] = 411.0
    b.quantity("co2").sensors[1].points["ref_zero"] = 0.0
    diffs = compare(a, b)
    assert len(diffs) == 2 and diffs[0].startswith("sen_co2_0_span")


def test_cmd_put():
    assert P.cmd_put("sen_co2_1_diff", 412.5) == "calput/sen_co2_1_diff/412.5"
    assert P.cmd_put("ref_co2_1_zero", None) == "calput/ref_co2_1_zero/nan"
    with pytest.raises(ValueError):
        P.cmd_put("bad/name", 1.0)


def _dated(t_zero, t_low):
    p = _cal_payload()
    q = next(q for q in p["q"] if q["name"] == "co2")
    q.update(t_low=t_low, t_high=None)
    for s in q["s"]:
        s.update(t_zero=t_zero, t_span=None)
    return P.CalSnapshot.from_payload(p)


def test_dates_are_restored_after_the_values():
    t = P.TIME_BASE + 3_661_234 * 60
    snap = _dated(t, t + 120)
    plan = plan_restore(snap, snap)
    assert [n for n, _ in plan.puts[12:]] == ["time_co2_0_zero", "time_co2_1_zero", "time_co2_0_diff"]
    assert plan.puts[12][1] == 3_661_234 and plan.puts[14][1] == 3_661_236
    assert P.cmd_put(*plan.puts[12]) == "calput/time_co2_0_zero/3661234"
    assert plan.values == 4                            # points, without the dates
    assert compare(snap, snap) == []
    assert compare(snap, _dated(t, None)) and not compare(_dated(None, None), snap)


def test_dates_are_not_sent_to_older_firmware():
    old = P.CalSnapshot.from_payload(_cal_payload())
    dated = _dated(P.TIME_BASE + 60, None)
    assert not any(n.startswith("time_") for n, _ in plan_restore(dated, old).puts)
    assert compare(dated, old) == []
