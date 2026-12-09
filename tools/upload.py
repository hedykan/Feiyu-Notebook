"""Copy a cartridge folder from this computer onto the device's card, over the serial console.

    python3 tools/upload.py tools/test/carts/jumpfish [--name jumpfish] [--port /dev/ttyACM0]
    python3 tools/upload.py --file tools/e2e/audio/basket.wav /tmp/basket.wav   # one file, any bytes

Each file goes as `write <path>` (an empty file) and then `append <path> "<piece>"` lines, each
waited for, short enough for one console line (160 bytes); pieces end on whole UTF-8 characters.
The same commands the mascot uses to write a file too big for one call. Then `check <name>` and
a size comparison with `ls`. Exit 1 on any failure.
"""
import argparse
import re
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent / "e2e"))
from e2e import DEFAULT_PORT, Port  # noqa: E402

PIECE = 96   # escaped bytes per append (the console line holds 160 with the command)


def escape(b):
    out = []
    for ch in b.decode("utf-8"):
        out.append({"\\": "\\\\", '"': '\\"', "\n": "\\n", "\t": "\\t", "\r": ""}.get(ch, ch))
    return out


def pieces(data):
    """Escaped pieces of at most PIECE bytes, never splitting a character."""
    cur, n = [], 0
    for e in escape(data):
        k = len(e.encode())
        if n + k > PIECE and cur:
            yield "".join(cur)
            cur, n = [], 0
        cur.append(e)
        n += k
    if cur:
        yield "".join(cur)


def command(port, line, want, timeout=5.0):
    """Send a line; the first status line after it, or None on timeout."""
    port.lines.clear()
    port.write_quiet(line)
    end = time.time() + timeout
    while time.time() < end:
        port.pump(0.02)
        for _, t in port.lines:
            if t.startswith("OK") or t.startswith("ERR"):
                return t
    return None


def upload_file(port, local, path):
    """One file of any bytes: write, then append64 lines of base64, then ls. A piece is as many
    bytes as fit the console line with the command and the path (a fixed 96 cut the last character
    off when the path was long, 11-21)."""
    import base64
    data = Path(local).read_bytes()
    step = (158 - len(f"append64 {path} ")) // 4 * 3
    t0 = time.time()
    r = command(port, f"write {path}", "OK")
    ok = r is not None and r.startswith("OK")
    for i in range(0, len(data), step) if ok else []:
        r = command(port, f"append64 {path} {base64.b64encode(data[i:i + step]).decode()}", "OK")
        if not r or not r.startswith("OK"):
            ok = False
            break
    port.lines.clear()
    port.write_quiet(f"ls {path.rsplit('/', 1)[0] or '/'}")
    port.pump(1.5)
    name = path.rsplit("/", 1)[1]
    size = next((int(m.group(2)) for _, t in port.lines for m in [re.match(r"^\| (\S+) (\d+)$", t)] if m and m.group(1) == name), None)
    ok = ok and size == len(data)
    print(f"UPLOAD {'OK' if ok else 'FAILED'} {path} bytes={len(data)} card={size} seconds={time.time() - t0:.0f}{'' if ok else ' ' + str(r)}", flush=True)
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("folder", nargs="?")
    ap.add_argument("--name", default="")
    ap.add_argument("--port", default=DEFAULT_PORT)
    ap.add_argument("--file", nargs=2, metavar=("LOCAL", "CARD_PATH"))
    a = ap.parse_args()
    if a.file:
        port = Port(a.port)
        port.open()
        port.echo = False
        port.pump(1.0)
        try:
            return upload_file(port, *a.file)
        finally:
            port.close()
    if not a.folder:
        ap.error("a cartridge folder, or --file LOCAL CARD_PATH")
    src = Path(a.folder)
    name = a.name or src.name
    files = sorted(p for p in src.rglob("*") if p.is_file())
    port = Port(a.port)
    port.open()
    port.echo = False
    port.pump(1.0)
    failed = 0
    t0 = time.time()
    for f in files:
        rel = f.relative_to(src).as_posix()
        path = f"/carts/{name}/{rel}"
        data = f.read_bytes()
        r = command(port, f"write {path}", "OK")
        ok = r is not None and r.startswith("OK")
        n = 0
        for p in pieces(data) if ok else []:
            r = command(port, f'append {path} "{p}"', "OK")
            if not r or not r.startswith("OK"):
                ok = False
                break
            n += 1
        print(f"  {'ok  ' if ok else 'FAIL'} {path} {len(data)} bytes in {n} pieces{'' if ok else ': ' + str(r)}", flush=True)
        failed += not ok
    r = command(port, f"check {name}", "OK", 10)
    print(f"  {r}", flush=True)
    failed += not (r and r.startswith("OK"))
    # sizes on the card against the files here
    for d in sorted({f.parent for f in files}):
        reld = d.relative_to(src).as_posix()
        dev = f"/carts/{name}" + ("" if reld == "." else "/" + reld)
        port.lines.clear()
        port.write_quiet(f"ls {dev}")
        port.pump(1.5)
        sizes = {}
        for _, t in port.lines:
            m = re.match(r"^\| (\S+) (\d+)$", t)
            if m:
                sizes[m.group(1)] = int(m.group(2))
        for f in files:
            if f.parent == d and sizes.get(f.name) != f.stat().st_size:
                print(f"  SIZE {dev}/{f.name}: card {sizes.get(f.name)} here {f.stat().st_size}", flush=True)
                failed += 1
    port.close()
    print(f"UPLOAD {'OK' if not failed else 'FAILED'} {name} files={len(files)} seconds={time.time() - t0:.0f}", flush=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
