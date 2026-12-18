from datetime import datetime, timezone, timedelta

import pytest

import protocol as P

# Lines as the firmware prints them (DlAt in src/dl_webui.h).
INFO = ('@info {"dev":"DL-01","ver":"v0.5","board":"cosime","mac":"38:44:BE:CB:A2:A0",'
        '"utc":1791553049,"clock":"manual"}')
CAL = ('@cal {"open":true,"pending":2,"utc":1791553050,"q":['
       '{"name":"co2","unit":"ppm","zu":"ppm","su":"ppm","modes":["zero","span","diff"],"n":2,"s":['
       '{"gain":1.004370,"offset":-2.500000,"flag":0,"ref_zero":0.000000,"sen_zero":2.490000,'
       '"ref_span":409.8700,"sen_span":410.5000,"ref_diff":null,"sen_diff":null},'
       '{"gain":1.000000,"offset":0.000000,"flag":-1,"ref_zero":null,"sen_zero":null,'
       '"ref_span":null,"sen_span":null,"ref_diff":null,"sen_diff":null}]},'
       '{"name":"pressure","unit":"Pa","zu":"Pa","su":"","modes":["zero"],"n":2,"s":[]}]}')
LIVE = ('@live {"open":true,"pending":0,"running":false,"q":"co2","unit":"ppm","utc":1791553051,'
        '"v":[{"s":0,"raw":412.3100,"cal":409.8000,"flag":0},{"s":1,"raw":null,"cal":null,"flag":-1}]}')
STEP = ('@step {"kind":"span","q":"co2","s":1,"point":null,"ref":409.8700,"meas":402.1000,'
        '"ok":false,"code":2,"err":"under 10 s since the zero - is the span gas stable?",'
        '"manual":false,"utc":1791553052}')
SAMPLE = '@sample {"q":"co2","s":0,"i":3,"v":411.2500}'


def test_parse_each_type():
    assert P.parse_line(INFO)[0] == "info"
    assert P.parse_line(CAL)[0] == "cal"
    assert P.parse_line(LIVE)[0] == "live"
    assert P.parse_line(STEP)[0] == "step"
    assert P.parse_line(SAMPLE)[0] == "sample"


def test_ignores_everything_else():
    for line in ("[ap] mode=AP ip=192.168.4.1 stations=0", "Calibration saved", "",
                 "@nonsense {}", "@info not json", "@info [1,2]"):
        assert P.parse_line(line) is None


def test_finds_line_glued_to_other_output():
    # The USB console can interleave output; the '@' line is searched, not anchored
    kind, payload = P.parse_line("[smp] enter heap=215496" + SAMPLE)
    assert kind == "sample" and payload["i"] == 3


def test_tolerates_crlf_and_trailing_space():
    assert P.parse_line(SAMPLE + "  \r") is not None


def test_info():
    info = P.LoggerInfo.from_payload(P.parse_line(INFO)[1])
    assert info.mac == "38:44:BE:CB:A2:A0" and info.utc == 1791553049 and info.board == "cosime"


def test_cal_snapshot():
    snap = P.CalSnapshot.from_payload(P.parse_line(CAL)[1])
    assert snap.open and snap.pending == 2 and snap.utc == 1791553050
    co2 = snap.quantity("co2")
    assert co2.count == 2 and co2.has_span and co2.has_diff
    assert co2.sensors[0].gain == pytest.approx(1.00437)
    assert co2.sensors[0].points["sen_span"] == pytest.approx(410.5)
    assert co2.sensors[1].points["ref_zero"] is None
    p = snap.quantity("pressure")
    assert not p.has_span and not p.has_diff and p.span_unit == ""
    assert snap.quantity("nope") is None


def test_live():
    live = P.Live.from_payload(P.parse_line(LIVE)[1])
    assert live.quantity == "co2" and live.unit == "ppm"
    assert live.readings[0].raw == pytest.approx(412.31)
    assert live.readings[1].raw is None
    # Plain calstat: every reading belongs to the selected quantity
    assert not live.all
    assert [r.quantity for r in live.readings] == ["co2", "co2"]
    assert len(live.of("co2")) == 2 and live.of("h2o") == []


def test_live_all():
    line = ('@live {"open":false,"pending":0,"running":false,"q":"h2o","unit":"mmol/mol",'
            '"all":true,"utc":1791553049,"v":['
            '{"q":"temperature","s":0,"raw":21.5,"cal":21.5,"flag":-1},'
            '{"q":"temperature","s":1,"raw":21.7,"cal":21.6,"flag":4},'
            '{"q":"h2o","s":0,"raw":7.53,"cal":7.53,"flag":-1},'
            '{"q":"h2o","s":1,"raw":10.47,"cal":7.54,"flag":3}]}')
    live = P.Live.from_payload(P.parse_line(line)[1])
    assert live.all and live.quantity == "h2o"
    assert [r.sensor for r in live.of("temperature")] == [0, 1]
    assert live.of("h2o")[1].cal == pytest.approx(7.54)


def test_live_polls_every_quantity():
    assert P.CMD_LIVE == "calstat/all"


def test_step():
    st = P.Step.from_payload(P.parse_line(STEP)[1])
    assert st.kind == "span" and st.sensor == 1 and not st.ok and st.code == 2
    assert "10 s" in st.err and st.point is None


def test_averaging_fields():
    # Firmware with calavg says how long each step averaged; older firmware does not.
    st = P.Step.from_payload({"kind": "zero", "q": "co2", "s": 0, "ok": True, "n": 30})
    assert st.readings == 30
    assert P.Step.from_payload({"kind": "zero", "q": "co2"}).readings is None
    s = P.Sample.from_payload({"q": "co2", "s": 0, "i": 3, "n": 30, "v": 401.0})
    assert (s.index, s.total) == (3, 30)
    assert P.LoggerInfo.from_payload({"avg": 30}).avg == 30
    assert P.LoggerInfo.from_payload({}).avg is None


def test_diff_needs_two_sensors():
    q = P.Quantity("co2", "ppm", "ppm", "ppm", ["zero", "span", "diff"], 1)
    assert not q.has_diff


def test_commands():
    assert P.cmd_zero("co2", 1, 0) == "cal/zero/co2/1/0"
    assert P.cmd_span("co2", 1, 409.87) == "cal/span/co2/1/409.87"
    assert P.cmd_span("h2o", 0, 1.31) == "cal/span/h2o/0/1.31"
    assert P.cmd_diff("o2", "high") == "cal/diff/o2/high"
    assert P.cmd_set("zero", "co2", 1, 12.07, 13.08) == "set/zero/co2/1/12.07/13.08"
    assert P.cmd_select("co2", 1) == "cal_select/co2/1"
    with pytest.raises(ValueError):
        P.cmd_diff("co2", "middle")
    with pytest.raises(ValueError):
        P.cmd_set("diff", "co2", 0, 1, 1)
    with pytest.raises(ValueError):
        P.cmd_zero("co2", 0, float("nan"))


def test_settime_is_utc():
    when = datetime(2026, 10, 15, 9, 5, 7, tzinfo=timezone.utc)
    assert P.cmd_settime(when) == "settime/2026/10/15/9/5/7"
    cest = when.astimezone(timezone(timedelta(hours=2)))
    assert P.cmd_settime(cest) == "settime/2026/10/15/9/5/7"


def test_flag_text_of_older_firmware():
    assert P.flag_text(0, 1) == "two-point"
    assert P.flag_text(4, 1) == "single-point offset"
    assert P.flag_text(42, 1) == "flag 42"


def test_message_lines():
    assert P.is_message_line("Calibration saved")
    assert not P.is_message_line("[dbg] sleeping")
    assert not P.is_message_line(SAMPLE)
    assert not P.is_message_line("   ")

def test_flag_schemes():
    # Firmware with "flags": 2 in calinfo: a bit set (1 one point, 2 two points,
    # 4 through the other sensor). Without it: the older -1..4.
    assert P.LoggerInfo.from_payload({"flags": 2}).flags == 2
    assert P.LoggerInfo.from_payload({}).flags == 1
    assert P.flag_text(0) == "raw (uncalibrated)"
    assert P.flag_text(2) == "own zero and span: line"
    assert P.flag_text(5).startswith("follows the other sensor: one diff point")
    assert P.flag_text(6).startswith("follows the other sensor: diff low and high")
    assert P.flag_text(0, 1) == "two-point"
    assert P.flag_text(-1, 1) == "raw (uncalibrated)"
    assert P.flag_text(9) == "flag 9"
