"""Send new firmware to an ESP32-S3 logger over WiFi.

    python scripts/wifi_upload.py <firmware.bin> [<logger address>]

The address defaults to 192.168.4.1, the logger's own hotspot. Normally run by
PlatformIO: pio run -e esp32s3-devkitc-wifi -t upload

This PC connects to the logger and pushes the image (protocol in src/dl_api.h,
"Firmware updates over WiFi"). Nothing connects back to the PC, so no firewall
rule is needed, unlike espota.
"""
import hashlib
import socket
import sys
import time

PORT = 3233
CHUNK = 4096


def read_line(sock, timeout):
    sock.settimeout(timeout)
    buf = b""
    while not buf.endswith(b"\n"):
        part = sock.recv(1)
        if not part:
            break
        buf += part
    return buf.decode("utf-8", "replace").strip()


def upload(path, host):
    data = open(path, "rb").read()
    md5 = hashlib.md5(data).hexdigest()
    print(f"Sending {path} ({len(data)} bytes, md5 {md5}) to {host}:{PORT}")
    try:
        sock = socket.create_connection((host, PORT), timeout=10)
    except OSError as e:
        print(f"Cannot reach the logger at {host}:{PORT}: {e}\n"
              "Is the PC on the logger's hotspot (WiFi button), and is its firmware from "
              "December 2026 or later? Older firmware needs one update over USB first.")
        return 1
    with sock:
        sock.sendall(f"YEDAFW1 {len(data)} {md5}\n".encode())
        reply = read_line(sock, 15)
        if reply != "OK":
            print(f"The logger refused the update: {reply or 'no answer'}")
            return 1
        t0 = time.time()
        sock.settimeout(30)
        shown = -1
        for off in range(0, len(data), CHUNK):
            sock.sendall(data[off:off + CHUNK])
            pct = (off + CHUNK) * 100 // len(data)
            if pct // 10 != shown:
                shown = pct // 10
                print(f"  {min(pct, 100):3d} %", flush=True)
        print(f"Sent in {time.time() - t0:.1f} s, waiting for the logger to check it")
        reply = read_line(sock, 60)
    if reply == "DONE":
        print("Done: the logger checked the firmware and is restarting with it. "
              "Its clock needs setting again, and its radio starts off.")
        return 0
    print(f"The update failed: {reply or 'no answer'}. The logger keeps its old firmware.")
    return 1


if __name__ == "__main__":
    if len(sys.argv) not in (2, 3):
        print(__doc__)
        sys.exit(2)
    sys.exit(upload(sys.argv[1], sys.argv[2] if len(sys.argv) == 3 else "192.168.4.1"))
