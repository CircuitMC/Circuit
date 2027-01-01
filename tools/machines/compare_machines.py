#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Lists the machines of random_machines.py that differ between two recordings, each with its first difference.

    compare_machines.py [-n] <official> <circuit> [row,column,layer]

`-n` leaves entities out.
"""
import sys, collections
NOITEMS = "-n" in sys.argv
if NOITEMS: sys.argv.remove("-n")
P = 14 if any(l.startswith(("title Random mix", "title Random big")) for l in open(sys.argv[1]).readlines()[:3]) else 17
L = lambda y: int(float(y) // 32)
def load(p):
    cells = collections.defaultdict(list); setup = collections.defaultdict(list); ents = {}
    for l in open(p):
        w = l.split()
        if not w or (w[0].startswith("entity") and NOITEMS): continue
        if w[0] == "change":
            x, z = int(w[3]), int(w[5]); cells[(z - 1) // P, (x - 1) // P, L(w[4])].append((int(w[1]), w[2], w[3:6], w[6], w[7]))
        elif w[0] == "at" and w[2] in ("set", "insert", "use"):
            setup[(int(w[5]) - 1) // P, (int(w[3]) - 1) // P, L(w[4])].append(l.strip())
        elif w[0] == "entity-added":
            c = (int(float(w[7]) - 1) // P, int(float(w[5]) - 1) // P, L(w[6])); ents[w[3]] = c
            cells[c].append((int(w[1]), w[2], ["add"], w[4], " ".join(k for k in w[11:] if not k.startswith("age"))))
        elif w[0] == "entity-removed" and w[3] in ents:
            cells[ents[w[3]]].append((int(w[1]), w[2], ["remove"], w[4], ""))
    return cells, setup
a, setup = load(sys.argv[1]); b, _ = load(sys.argv[2])
only = tuple(map(int, sys.argv[3].split(","))) if len(sys.argv) > 3 else None
bad = 0
for c in sorted(set(a) | set(b) | set(setup)):
    if only and c != only: continue
    u, v = a[c], b[c]
    i = next((i for i in range(max(len(u), len(v))) if i >= len(u) or i >= len(v) or u[i] != v[i]), None)
    if i is None: continue
    bad += 1
    sh = lambda r: "-" if r is None else f"{r[0]} {r[1]} {' '.join(r[2])} {r[3]} {r[4]}".replace("minecraft:", "")
    print(f"cell {c}: {i} equal of {len(u)}/{len(v)}")
    for k in range(max(0, i - 3) if only else i, i + (12 if only else 1)):
        x = u[k] if k < len(u) else None; y = v[k] if k < len(v) else None
        print("   official", sh(x)); print("   circuit ", sh(y))
print(f"{bad} of {len(setup)} cells differ")
