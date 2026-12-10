#!/usr/bin/env python3
"""Send one control message to the P4 serial screen (protocol v2).

Examples:
  python tools/p4_cmd.py standby -p COM58
  python tools/p4_cmd.py wake    -p COM58
  python tools/p4_cmd.py clear   -p COM58
  python tools/p4_cmd.py stop    -p COM58

STANDBY clears the frame buffers, sends DCS 53h WRCTRLD with BL=0 (the JD9365
cuts the module's own backlight circuit) and DISPOFF.  That is a real backlight
off, not just a black picture: the 15-pin FFC has no backlight enable pin, so
this DCS bit is the only software route to unlit LEDs.

Any STREAM_START / PLAY / FRM automatically wakes the panel; WAKE does it
explicitly (DISPON + brightness 51h=FF + 53h BL=1).

The protocol port is the high-speed CDC (COM58 / /dev/ttyACM*), not the
USB-Serial/JTAG log port (COM36).
"""

import argparse
import struct
import sys
import time

try:
    import serial
except ImportError:
    sys.exit("pyserial is required: python -m pip install pyserial")

COMMANDS = {
    "stop": 3,
    "clear": 4,
    "standby": 9,
    "wake": 10,
}


def frame(msg_type: int, payload: bytes = b"", seq: int = 0) -> bytes:
    return b"P4SC" + bytes([msg_type]) + struct.pack("<H", seq) + struct.pack("<I", len(payload)) + payload


def main() -> int:
    parser = argparse.ArgumentParser(description="Send a P4 screen control command")
    parser.add_argument("command", choices=sorted(COMMANDS))
    parser.add_argument("-p", "--port", default="COM58", help="CDC protocol port (default COM58)")
    parser.add_argument("--baud", type=int, default=115200, help="baud rate (CDC ignores this)")
    parser.add_argument("--reply", type=float, default=1.0, help="seconds to wait for replies")
    args = parser.parse_args()

    command = COMMANDS[args.command]
    try:
        ser = serial.Serial(args.port, args.baud, timeout=0.2)
    except Exception as exc:  # noqa: BLE001 - show a clean error to the user
        sys.exit(f"cannot open {args.port}: {exc}")

    try:
        # Match p4bridge: DTR on, RTS off.
        ser.dtr = True
        ser.rts = False
        time.sleep(0.1)
        ser.reset_input_buffer()
        ser.write(frame(command))
        ser.flush()

        deadline = time.time() + max(0.0, args.reply)
        while time.time() < deadline:
            line = ser.readline()
            if line:
                print(line.decode("utf-8", "replace").rstrip())
    finally:
        ser.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
