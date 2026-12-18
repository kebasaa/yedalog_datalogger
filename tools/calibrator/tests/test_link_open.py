"""The message for a serial port that does not open: on Linux, a refused port
points to the dialout group."""
import errno

import serial

import link


def refused(port):
    # What pyserial raises on Linux for a port this user may not open
    return serial.SerialException(errno.EACCES,
                                  f"could not open port {port}: [Errno 13] Permission denied")


def test_linux_refused_port_names_dialout(monkeypatch):
    monkeypatch.setattr(link.sys, "platform", "linux")
    msg = link.open_error("/dev/ttyACM0", refused("/dev/ttyACM0"))
    assert msg.startswith("Cannot open /dev/ttyACM0, retrying:")
    assert "usermod -aG dialout" in msg


def test_other_errors_and_systems_get_no_hint(monkeypatch):
    monkeypatch.setattr(link.sys, "platform", "linux")
    missing = serial.SerialException(errno.ENOENT, "could not open port /dev/ttyACM0: "
                                                   "[Errno 2] No such file or directory")
    assert "dialout" not in link.open_error("/dev/ttyACM0", missing)
    for system in ("win32", "darwin"):
        monkeypatch.setattr(link.sys, "platform", system)
        assert "dialout" not in link.open_error("COM6", refused("COM6"))
