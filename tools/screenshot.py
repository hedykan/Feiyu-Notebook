"""Take the device's screen as a PNG, over the serial console (reads /sys/screen?scale=1).

    python3 tools/screenshot.py out.png [--scale 3] [--port /dev/ttyACM0]

While a pixel cartridge runs the screen comes back by palette index (D61): the PNG is exactly what
the panel shows. Elsewhere it is the nearest of the 16 theme colours (close, not exact).
Python's standard library only (zlib): runs on the e2e host as it is.
"""
import argparse
import re
import struct
import sys
import time
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent / "e2e"))
from e2e import DEFAULT_PORT, Port, read_block  # noqa: E402


def png(path, w, h, rgb_rows, scale):
    raw = bytearray()
    for row in rgb_rows:
        line = bytearray()
        for r, g, b in row:
            line += bytes((r, g, b)) * scale
        for _ in range(scale):
            raw += b"\x00" + line
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    data = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w * scale, h * scale, 8, 2, 0, 0, 0))
    data += chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b"")
    Path(path).write_bytes(data)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--scale", type=int, default=3)
    ap.add_argument("--port", default=DEFAULT_PORT)
    ap.add_argument("--mode", default="rgb", help="rgb: every colour as it is (default); auto: palette / nearest theme colour")
    a = ap.parse_args()
    port = Port(a.port)
    port.open()
    port.echo = False
    port.pump(0.3)
    port.lines.clear()
    # all its lines: read gives 200 by default, and portrait (D24) is 240 rows and a head or two
    port.write_quiet((f"read /sys/screen?scale=1&mode={a.mode}" if a.mode != "auto" else "read /sys/screen?scale=1") + " 1 300")
    block, end = None, time.time() + 30
    while block is None and time.time() < end:
        port.pump(0.1)
        block = read_block([t for _, t in port.lines])
    port.close()
    if not block:
        print("SCREENSHOT FAILED: no screen came back")
        return 1
    head = block[0]
    w, h = int(re.search(r"w=(\d+)", head).group(1)), int(re.search(r"h=(\d+)", head).group(1))
    if "mode=rgb" in head:   # 4 hex digits of RGB565 a pixel
        def c565(v):
            r, g, b = v >> 11, (v >> 5) & 63, v & 31
            return (r << 3 | r >> 2, g << 2 | g >> 4, b << 3 | b >> 2)
        rows = [[c565(int(r[i:i + 4], 16)) for i in range(0, len(r), 4)] for r in block[1:1 + h]]
    else:
        colours = {}
        for k, v in re.findall(r"(\w)=(?:\w+:)?([0-9a-f]{6})", block[1]):
            colours[k] = tuple(int(v[i:i + 2], 16) for i in (0, 2, 4))
        rows = [[colours.get(ch, (255, 0, 255)) for ch in r] for r in block[2:2 + h]]
    png(a.out, w, h, rows, a.scale)
    print(f"SCREENSHOT {a.out} {w}x{h} {re.search(r'mode=(\w+)', head).group(1)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
