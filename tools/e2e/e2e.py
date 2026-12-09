#!/usr/bin/env python3
"""Device acceptance over the serial console (Python stdlib only: termios, no pyserial).

  e2e.py run  [--port P] [--reset-cmd CMD] script.txt   run an acceptance script, exit 1 on failure
  e2e.py send [--port P] LINE...                        send console lines, print the replies
                                                        ("sleep N" pauses N seconds)

Script format, one directive per line ('#' starts a comment line):

  @ <id> <title>          start an acceptance item; results are grouped by item
  > <console line>        send a line to the device
  ? <regex>               expect: some line received after the last '>' matches, within the timeout
  ? <regex> :: <expr>     ... and the Python expression over the regex's named groups is true
                          (groups that look like numbers are numbers): ? fps=(?P<fps>[\\d.]+) :: fps >= 29
  ?! <regex>              no line received since the last '>' matches (checked at once: put it after
                          a '?' that waited for the reply's last line)
  ! <regex>               reject: fail if any line from here to the next reset (or the end) matches
  = <file>                the "| " lines of the READ block after the last '>' (up to its END line)
                          equal the file's lines ("+ " lines continue the line before); the file
                          path is relative to the repository (the desktop test writes the same file)
  ~ <seconds>             wait, collecting output
  timeout <seconds>       how long '?' and '=' wait (default 5)
  reset                   hard-reset the device (closes the port, runs --reset-cmd, reopens it);
                          rejects declared before it stop applying (a reset prints BOOT again)

Every received line is echoed with a timestamp, so the run log is the evidence.
"""
import argparse
import os
import re
import select
import subprocess
import sys
import termios
import time

# the stable name first: a reset can bring the device back as another ttyACM number (11-25: a
# run lost the port half way after m1's power cycle)
DEFAULT_PORT = next(iter(sorted(__import__("glob").glob("/dev/serial/by-id/usb-Espressif*"))), "/dev/ttyACM0")
DEFAULT_RESET = ("~/.arduino15/packages/m5stack/tools/esptool_py/5.0.dev1/esptool "
                 "--chip esp32s3 -p {port} --after hard_reset chip_id")


KEEPALIVE = 20   # seconds without anything from the device before an empty line goes to it


class Port:
    def __init__(self, path):
        self.path = path
        self.fd = None
        self.buf = b""
        self.lines = []   # (time, text)
        self.t0 = time.time()
        self.echo = True  # False: received lines are kept, not printed (file content that may hold a key)
        self.last_rx = time.time()

    def open(self, wait=15.0):
        end = time.time() + wait
        while True:
            try:
                self.fd = os.open(self.path, os.O_RDWR | os.O_NOCTTY)
                break
            except OSError:
                if time.time() > end:
                    raise
                time.sleep(0.2)
        a = termios.tcgetattr(self.fd)
        a[0] = 0
        a[1] = 0
        a[3] = 0
        a[2] |= termios.CLOCAL | termios.CREAD
        a[4] = a[5] = termios.B115200
        termios.tcsetattr(self.fd, termios.TCSANOW, a)

    def close(self):
        if self.fd is not None:
            os.close(self.fd)
            self.fd = None

    def pump(self, seconds):
        """Read for up to `seconds`, splitting complete lines into self.lines.

        Quiet for KEEPALIVE seconds, the device gets an empty line (the console ignores it): the
        USB serial link otherwise went quiet both ways, and the device's output was dropped until the
        host sent something (7.6, 11-22: 15 minutes of her steps lost, her reply held back)."""
        end = time.time() + seconds
        while True:
            left = end - time.time()
            if left <= 0:
                break
            if time.time() - self.last_rx > KEEPALIVE:
                try:
                    os.write(self.fd, b"\n")
                except OSError:
                    pass
                self.last_rx = time.time()
            try:
                r, _, _ = select.select([self.fd], [], [], min(left, 0.05))
                if r:
                    data = os.read(self.fd, 4096)
                    if data:
                        self.last_rx = time.time()
                    else:
                        time.sleep(0.05)
                    self.buf += data
            except OSError:
                time.sleep(0.1)   # the device went away (reset): keep waiting
                continue
            while b"\n" in self.buf:
                line, self.buf = self.buf.split(b"\n", 1)
                text = line.decode("utf-8", "replace").rstrip("\r")
                self.lines.append((time.time(), text))
                if self.echo:
                    print(f"  [{time.time() - self.t0:7.2f}] {text[:300]}", flush=True)

    def write_quiet(self, line):
        """Send a line without printing it (a secret's value)."""
        os.write(self.fd, (line + "\n").encode())

    def send(self, line):
        os.write(self.fd, (line + "\n").encode())
        print(f"  [{time.time() - self.t0:7.2f}] > {line}", flush=True)


def numberize(groups):
    out = {}
    for k, v in groups.items():
        try:
            out[k] = int(v)
        except (TypeError, ValueError):
            try:
                out[k] = float(v)
            except (TypeError, ValueError):
                out[k] = v
    return out


def read_block(lines):
    """The '| ' lines of the first complete READ ... END block, prefixes removed; None if none yet."""
    got, inside = [], False
    for t in lines:
        if not inside and t.startswith("READ "):
            inside = True
        elif inside and t.startswith("END "):
            return got
        elif inside and t.startswith("| "):
            got.append(t[2:])
        elif inside and t.startswith("+ ") and got:
            got[-1] += t[2:]
    return None


def run_script(args):
    seen = {}   # named groups of every check that passed: later expressions may use them
    path = args.script
    steps = []
    for n, raw in enumerate(open(path, encoding="utf-8").read().splitlines(), 1):
        s = raw.strip()
        if not s or s.startswith("#"):
            continue
        steps.append((n, s))

    port = Port(args.port)
    port.open()
    port.pump(0.5)
    timeout = 5.0
    mark = len(port.lines)       # index of the first line after the last '>'
    rejects = []                 # [regex, from index, item, line no, to index or None]
    item = ("-", "")
    results = []                 # (item id, title, ok, what)
    order = []

    def record(ok, what):
        results.append((item[0], item[1], ok, what))
        if item[0] not in order:
            order.append(item[0])
        print(f"{'PASS' if ok else 'FAIL'} [{item[0]}] {what}", flush=True)

    for n, s in steps:
        if s.startswith("@"):
            parts = s[1:].strip().split(None, 1)
            item = (parts[0], parts[1] if len(parts) > 1 else "")
            print(f"== {item[0]} {item[1]}", flush=True)
            if item[0] not in order:
                order.append(item[0])
        elif s.startswith(">"):
            port.pump(0.05)
            mark = len(port.lines)
            port.send(s[1:].strip())
        elif s.startswith("?!"):
            rx = re.compile(s[2:].strip())
            bad = [t for _, t in port.lines[mark:] if rx.search(t)]
            record(not bad, f"line {n}: none of /{rx.pattern}/" + (f" -- got: {bad[0][:120]}" if bad else ""))
        elif s.startswith("?"):
            body = s[1:].strip()
            expr = None
            if " :: " in body:
                body, expr = body.split(" :: ", 1)
            rx = re.compile(body)
            end = time.time() + timeout
            hit, why = None, "no matching line"
            i = mark
            while True:
                while i < len(port.lines):
                    m = rx.search(port.lines[i][1])
                    i += 1
                    if not m:
                        continue
                    if expr is None:
                        hit = m
                        break
                    try:
                        env = dict(seen)   # values named by earlier checks, then this line's
                        env.update(numberize(m.groupdict()))
                        if eval(expr, {"__builtins__": {}}, env):
                            hit = m
                            break
                        why = f"matched but {expr} is false for {numberize(m.groupdict())}"
                    except Exception as e:   # noqa: BLE001 - report any bad expression as a failure
                        why = f"expression error: {e}"
                if hit or time.time() > end:
                    break
                port.pump(0.1)
            label = f"line {n}: /{body}/" + (f" :: {expr}" if expr else "")
            if hit:
                seen.update(numberize(hit.groupdict()))
            record(bool(hit), label if hit else f"{label} -- {why}")
        elif s.startswith("!"):
            rejects.append([re.compile(s[1:].strip()), len(port.lines), item, n, None])
        elif s.startswith("="):
            ref = os.path.join(os.path.dirname(os.path.abspath(path)), "..", "..", s[1:].strip())
            want = open(ref, encoding="utf-8").read().splitlines()
            end = time.time() + timeout
            block = None
            while True:
                block = read_block([t for _, t in port.lines[mark:]])
                if block is not None or time.time() > end:
                    break
                port.pump(0.1)
            if block is None:
                record(False, f"line {n}: = {s[1:].strip()} -- no complete READ ... END block")
            elif block == want:
                record(True, f"line {n}: = {s[1:].strip()} ({len(want)} lines identical)")
            else:
                i = next((i for i in range(min(len(block), len(want))) if block[i] != want[i]), min(len(block), len(want)))
                a = want[i] if i < len(want) else "<end>"
                b = block[i] if i < len(block) else "<end>"
                record(False, f"line {n}: = {s[1:].strip()} -- line {i + 1} differs: want {a[:100]!r} got {b[:100]!r}")
        elif s.startswith("~"):
            port.pump(float(s[1:].strip()))
        elif s.startswith("timeout "):
            timeout = float(s.split()[1])
        elif s == "reset":
            for r in rejects:
                if r[4] is None:
                    r[4] = len(port.lines)
            port.close()
            cmd = args.reset_cmd.format(port=args.port)
            print(f"  reset: {cmd}", flush=True)
            r = subprocess.run(os.path.expanduser(cmd), shell=True, capture_output=True, text=True)
            if r.returncode != 0:
                print(r.stdout[-400:], r.stderr[-400:])
                record(False, f"line {n}: reset failed ({r.returncode})")
            time.sleep(1.0)
            port.open()
            mark = len(port.lines)
        else:
            sys.exit(f"{path}:{n}: unknown directive: {s}")

    port.pump(0.5)
    for rx, start, it, n, stop in rejects:
        bad = [t for _, t in port.lines[start:stop] if rx.search(t)]
        saved = item
        item = it
        record(not bad, f"line {n}: never /{rx.pattern}/" + (f" -- got: {bad[0][:120]}" if bad else ""))
        item = saved
    port.close()

    print("\nSUMMARY " + os.path.basename(path))
    failed = 0
    titles = {r[0]: r[1] for r in results}
    for it in order:
        rs = [r for r in results if r[0] == it]
        if not rs:
            continue
        ok = all(r[2] for r in rs)
        failed += not ok
        print(f"  {'PASS' if ok else 'FAIL'}  {it:6} {titles.get(it, '')}  ({sum(r[2] for r in rs)}/{len(rs)} checks)")
    print(f"{'ALL PASSED' if not failed else f'{failed} ITEM(S) FAILED'}")
    return 1 if failed else 0


def send(args):
    port = Port(args.port)
    port.open()
    port.pump(1.0)
    for line in args.lines:
        if line.startswith("sleep "):
            port.pump(float(line[6:]))
            continue
        port.send(line)
        port.pump(args.wait)
    port.close()
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("run")
    r.add_argument("--port", default=DEFAULT_PORT)
    r.add_argument("--reset-cmd", default=DEFAULT_RESET)
    r.add_argument("script")
    s = sub.add_parser("send")
    s.add_argument("--port", default=DEFAULT_PORT)
    s.add_argument("--wait", type=float, default=0.8, help="seconds to collect replies after each line")
    s.add_argument("lines", nargs="+")
    a = ap.parse_args()
    sys.exit(run_script(a) if a.cmd == "run" else send(a))


if __name__ == "__main__":
    main()
