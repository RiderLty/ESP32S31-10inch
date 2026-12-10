#!/usr/bin/env python3
"""Push an image (or every frame of a GIF) to the ESP32-P4 serial screen.

Protocol (see main/image_rx.c), all little-endian:

    b"IMG1" | u16 x | u16 y | u16 w | u16 h | u32 len | w*h*2 bytes RGB565

The board answers "OK\\n" per frame.

Usage:
    python tools/send_image.py picture.gif -p COM36
    python tools/send_image.py picture.gif -p COM36 --loop
"""
import argparse
import struct
import sys
import time

import numpy as np
import serial
from PIL import Image, ImageSequence

SCREEN_W, SCREEN_H = 800, 1280


def to_rgb565_frame(img: Image.Image) -> bytes:
    """Fit `img` into the screen (letterboxed) and return RGB565 LE bytes."""
    img = img.convert("RGB")
    scale = min(SCREEN_W / img.width, SCREEN_H / img.height)
    size = (max(1, int(img.width * scale)), max(1, int(img.height * scale)))
    img = img.resize(size, Image.LANCZOS)

    canvas = Image.new("RGB", (SCREEN_W, SCREEN_H), (0, 0, 0))
    canvas.paste(img, ((SCREEN_W - size[0]) // 2, (SCREEN_H - size[1]) // 2))

    a = np.asarray(canvas, dtype=np.uint16)
    r = (a[:, :, 0] & 0xF8) << 8
    g = (a[:, :, 1] & 0xFC) << 3
    b = (a[:, :, 2] & 0xF8) >> 3
    return (r | g | b).astype("<u2").tobytes()


def send_frame(ser: serial.Serial, data: bytes, timeout: float = 10.0) -> float:
    header = b"IMG1" + struct.pack("<HHHHI", 0, 0, SCREEN_W, SCREEN_H, len(data))
    t0 = time.time()
    ser.write(header)

    view = memoryview(data)
    chunk = 32 * 1024
    for i in range(0, len(view), chunk):
        ser.write(view[i:i + chunk])
    ser.flush()

    # Wait for the board's ACK, skipping any leftover log text.
    deadline = time.time() + timeout
    tail = b""
    while time.time() < deadline:
        tail += ser.read(64)
        if b"OK" in tail:
            return time.time() - t0
    raise TimeoutError("no ACK from the board (is LCD_SERIAL_IMAGE enabled?)")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("-p", "--port", default="COM36")
    ap.add_argument("--loop", action="store_true", help="loop a GIF forever")
    ap.add_argument("--delay", type=float, default=None, help="seconds between frames")
    args = ap.parse_args()

    im = Image.open(args.image)
    frames = []
    durations = []
    for frame in ImageSequence.Iterator(im):
        durations.append((frame.info.get("duration") or 100) / 1000.0)
        frames.append(to_rgb565_frame(frame.copy()))

    ser = serial.Serial()
    ser.port = args.port
    ser.baudrate = 115200
    ser.timeout = 0.05
    ser.write_timeout = 10
    ser.dsrdtr = False
    ser.rtscts = False
    ser.open()
    ser.dtr = False
    ser.rts = False
    # Opening the CDC port can reset the board; wait for it to reach image mode.
    time.sleep(2.5)

    print(f"{len(frames)} frame(s), {len(frames[0])} bytes each")
    try:
        index = 0
        while True:
            dt = send_frame(ser, frames[index % len(frames)])
            print(f"frame {index % len(frames)}: {dt:.2f}s ({len(frames[0]) / dt / 1024:.0f} KB/s)")
            index += 1
            if index >= len(frames) and not args.loop:
                break
            delay = args.delay if args.delay is not None else durations[(index - 1) % len(frames)]
            time.sleep(max(0.0, delay))
    except KeyboardInterrupt:
        pass
    finally:
        ser.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
