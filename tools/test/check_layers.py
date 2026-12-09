#!/usr/bin/env python3
"""G-08 / G-13: the three parts stay apart, and the core stays a core.
  - the assistant layer (helper) writes nothing: no notebook, no file writes
  - the notebook (book) calls no model and no network
  - the core (the notebook's own since D22) knows nothing of the notebook layer: no include of ../nb
"""
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
NB = os.path.join(ROOT, "firmware", "notebook", "src", "nb")
bad = []


def src(name):
    with open(os.path.join(NB, name), encoding="utf-8") as f:
        return re.sub(r"//.*", "", f.read())


for f in ("helper.cpp", "helper.h"):
    s = src(f)
    if re.search(r'#include "book\.h"|book::', s):
        bad.append(f"{f}: the assistant layer reaches the notebook")
    if re.search(r"fs::(write|append|writeFrom|remove|rename)\b", s):
        bad.append(f"{f}: the assistant layer writes files")
for f in ("book.cpp", "book.h"):
    s = src(f)
    if re.search(r'#include "(helper\.h|\.\./core/net/[^"]*)"|net::|helper::', s):
        bad.append(f"{f}: the notebook reaches the network or the model")
for f in os.listdir(NB):
    if f.endswith((".cpp", ".h")) and f not in ("book.cpp", "book.h") and re.search(r'"/saves/nb', src(f)):
        bad.append(f"{f}: a path into the vault outside the notebook")
CORE = os.path.join(ROOT, "firmware", "notebook", "src", "core")
for d, _, names in os.walk(CORE):
    for n in names:
        if n.endswith((".cpp", ".h", ".c")):
            with open(os.path.join(d, n), encoding="utf-8", errors="replace") as f:
                if re.search(r'#include "[./]*nb/', f.read()):
                    bad.append(f"{os.path.relpath(os.path.join(d, n), ROOT)}: the core includes the notebook layer")
tracked = subprocess.run(["git", "ls-files"], cwd=ROOT, capture_output=True, text=True).stdout.split()
if any(t.startswith("build/") for t in tracked):
    bad.append("build/ is tracked")

for b in bad:
    print("FAIL", b)
print("check_layers:", "ok" if not bad else f"{len(bad)} problem(s)")
sys.exit(1 if bad else 0)
