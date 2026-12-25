#!/usr/bin/env python3
"""Read the battery box's USB log across deep sleeps.

The XIAO ESP32-S3 logs over its built-in USB port, which disappears from the
computer every time the chip goes to deep sleep and comes back when it wakes.
`esphome logs` gives up at the first disconnect; this waits for the port to
come back and carries on, stamping each line with the computer's clock.

Run with the Device Builder's Python (it has pyserial):

  "$HOME/Library/Application Support/io.esphome.builder/python/bin/python3" \
      tools/battery/serial_log.py --out ~/smart-litterbox/data/recordings/battery-bench-$(date +%F).log

Lines with "battery" are the wake figures (bench log every N checks, and each
full wake). Ctrl-C to stop.
"""

import argparse
import glob
import sys
import time
from datetime import datetime

import serial


def find_port(pattern: str) -> str | None:
    ports = sorted(glob.glob(pattern))
    return ports[0] if ports else None


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", default="/dev/cu.usbmodem*", help="device path or glob (default: %(default)s)")
    ap.add_argument("--out", help="also append every line to this file")
    args = ap.parse_args()
    out = open(args.out, "a", buffering=1) if args.out else None

    def emit(line: str) -> None:
        stamped = f"{datetime.now().strftime('%H:%M:%S.%f')[:-3]} {line}"
        print(stamped, flush=True)
        if out:
            out.write(stamped + "\n")

    gone_since = None
    while True:
        port = find_port(args.port)
        if port is None:
            if gone_since is None:
                gone_since = time.monotonic()
            time.sleep(0.05)
            continue
        try:
            with serial.Serial(port, 115200, timeout=0.5) as s:
                if gone_since is not None:
                    emit(f"--- port back after {time.monotonic() - gone_since:.1f} s")
                    gone_since = None
                buf = b""
                while True:
                    chunk = s.read(512)
                    if not chunk:
                        continue
                    buf += chunk
                    while b"\n" in buf:
                        line, buf = buf.split(b"\n", 1)
                        emit(line.decode("utf-8", "replace").rstrip("\r"))
        except (serial.SerialException, OSError):
            gone_since = time.monotonic()
            time.sleep(0.05)
        except KeyboardInterrupt:
            sys.exit(0)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
