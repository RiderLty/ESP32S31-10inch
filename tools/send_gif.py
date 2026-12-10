#!/usr/bin/env python3
"""Upload a GIF/image sequence to the ESP32-P4 serial screen and play it.

Protocol (see main/screen_proto.h), little-endian:

    "P4SC" | u8 type | u16 seq | u32 len | payload
    type 1 FRM  : u16 delay_ms | JPEG bytes (already 800x1280)
    type 2 PLAY : u16 loops (0 = forever)
    type 3 STOP
    type 4 CLEAR: stop + black screen
    type 5 RESET: stop + empty the frame pool

The board answers every message with "OK <type> <seq> frames=<n> free=<bytes>"
and reports "EVT stats ..." (fps, JPEG decode time) after each playback loop,
all over the USB CDC port (COM58).

Frames are encoded as baseline JPEG on the host (the P4 hardware decoder does
not take progressive files) and stored in the board's 24 MB PSRAM frame pool;
playback then runs off the board's own clock, so USB jitter does not affect the
animation timing.

Usage:
    python tools/send_gif.py E:\\Pictures\\123123123.gif
    python tools/send_gif.py anim.gif --watch 10      # print fps/decode stats for 10 s
    python tools/send_gif.py poster.png --still
    python tools/send_gif.py landscape.jpg --still -r 90    # rotate 90 deg clockwise
    python tools/send_gif.py wide.gif -r auto               # landscape -> rotated to fill the portrait panel
"""
import argparse
import io
import struct
import sys
import time

import serial
from PIL import Image, ImageOps, ImageSequence

W, H = 800, 1280
MAGIC = b"P4SC"
TYPE_FRM, TYPE_PLAY, TYPE_STOP, TYPE_CLEAR, TYPE_RESET = 1, 2, 3, 4, 5


# Clockwise rotation in degrees -> PIL transpose (PIL's ROTATE_* are counter-clockwise).
_ROTATE = {
    90: Image.Transpose.ROTATE_270,
    180: Image.Transpose.ROTATE_180,
    270: Image.Transpose.ROTATE_90,
}


def resolve_rotation(rotate: str, width: int, height: int) -> int:
    """Turn the --rotate argument into 0/90/180/270 (clockwise)."""
    if rotate == "auto":
        # The panel is portrait: turn landscape pictures so they fill it.
        return 90 if width > height else 0
    return int(rotate)


def compose(frame: Image.Image, rotation: int = 0) -> Image.Image:
    """Rotate (clockwise) and letterbox the frame into the 800x1280 screen."""
    frame = frame.convert("RGB")
    if rotation:
        frame = frame.transpose(_ROTATE[rotation])
    scale = min(W / frame.width, H / frame.height)
    size = (max(1, int(frame.width * scale)), max(1, int(frame.height * scale)))
    frame = frame.resize(size, Image.LANCZOS)
    canvas = Image.new("RGB", (W, H), (0, 0, 0))
    canvas.paste(frame, ((W - size[0]) // 2, (H - size[1]) // 2))
    return canvas


def encode_jpeg(img: Image.Image, quality: int) -> bytes:
    buf = io.BytesIO()
    img.save(buf, format="JPEG", quality=quality, subsampling=0, optimize=True, progressive=False)
    return buf.getvalue()


class Link:
    def __init__(self, port: str):
        self.ser = serial.Serial(port, 115200, timeout=0.05, write_timeout=10)
        self.rx = b""

    def lines(self, timeout: float):
        """Yield complete text lines received within `timeout` seconds."""
        deadline = time.time() + timeout
        while time.time() < deadline:
            self.rx += self.ser.read(256)
            while b"\n" in self.rx:
                line, self.rx = self.rx.split(b"\n", 1)
                yield line.decode(errors="replace").strip()

    def send(self, mtype: int, seq: int, payload: bytes = b"", ack: bool = True, timeout: float = 10) -> str:
        self.ser.write(MAGIC + struct.pack("<BHI", mtype, seq & 0xFFFF, len(payload)) + payload)
        self.ser.flush()
        if not ack:
            return ""
        for line in self.lines(timeout):
            if line.startswith("OK"):
                return line
            if line:
                print(f"\n  board: {line}")
        raise TimeoutError(f"no ACK for message type {mtype} seq {seq}")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("-p", "--port", default="COM58", help="USB-OTG HS CDC port of the board")
    ap.add_argument("-q", "--quality", type=int, default=80)
    ap.add_argument("--no-ack", action="store_true", help="do not wait for per-frame ACKs")
    ap.add_argument("--append", action="store_true", help="keep frames already on the board")
    ap.add_argument("--still", action="store_true", help="show one frame and stop")
    ap.add_argument("--loops", type=int, default=0, help="0 = forever")
    ap.add_argument("--watch", type=float, default=0, help="print board events for N seconds after PLAY")
    ap.add_argument("-r", "--rotate", choices=["0", "90", "180", "270", "auto"], default="0",
                    help="rotate clockwise before fitting to the screen; auto = turn landscape images by 90")
    args = ap.parse_args()

    im = Image.open(args.image)
    if getattr(im, "n_frames", 1) == 1:
        # Photos: honour the EXIF orientation first, so --rotate is relative to how the picture looks.
        im = ImageOps.exif_transpose(im)
    rotation = resolve_rotation(args.rotate, im.width, im.height)
    if rotation:
        print(f"rotate {rotation} deg clockwise")
    frames = []
    delays = []
    for frame in ImageSequence.Iterator(im):
        delays.append(int((frame.info.get("duration") or 100)))
        frames.append(encode_jpeg(compose(frame.copy(), rotation), args.quality))
    if args.still:
        frames, delays = frames[:1], delays[:1]

    total = sum(len(f) for f in frames)
    avg_delay = sum(delays) / len(delays)
    print(f"{len(frames)} frame(s), {total / 1024:.0f} KB total, avg {total / len(frames) / 1024:.0f} KB/frame, "
          f"GIF timing avg {avg_delay:.0f} ms/frame ({1000 / avg_delay:.1f} fps)")

    link = Link(args.port)
    ack = not args.no_ack

    if not args.append:
        print("reset:", link.send(TYPE_RESET, 0))

    t0 = time.time()
    last = ""
    for i, (jpg, delay) in enumerate(zip(frames, delays)):
        last = link.send(TYPE_FRM, i, struct.pack("<H", delay) + jpg, ack=ack)
        print(f"\r  upload {i + 1}/{len(frames)}", end="", flush=True)
    dt = time.time() - t0
    print(f"\nuploaded in {dt:.2f}s ({total / dt / 1024:.0f} KB/s)  {last}")

    loops = 1 if args.still else args.loops  # a one-frame, one-loop play leaves the picture on screen
    print("play:", link.send(TYPE_PLAY, 0, struct.pack("<H", loops)))
    for line in link.lines(args.watch):
        if line:
            print("  board:", line)
    link.ser.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
