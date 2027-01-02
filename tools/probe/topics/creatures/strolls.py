# SPDX-License-Identifier: AGPL-3.0-only
"""Where farm animals stroll when the ground is not the same everywhere, seed 2718. Twelve of a kind, kept by
PersistenceRequired, each in the middle of its own place of 17x17 blocks, 2000 turns, nobody near.
Per animal a path of [turn, x, y, z], one entry where it changed by more than .002.
"stone east": grass in the west half, stone in the east. "steps": the ground rises by one block every third block to the east.
"cliff": four blocks deep to the east. "drop": three, "ledge": two blocks deep. "pool": still water east. "pen": fences around 5x5 blocks.
"dark": a roof five blocks above the east half. Compare the share of time on each side, and whether a walk ever crosses over.
"""
from probekit import field

KINDS = ("cow", "sheep", "pig", "chicken")
SPOTS = [(x, z) for z in range(-48, 32, 20) for x in range(-40, 20, 20)]
PLACES = {
    "plain": (),
    "stone east": ("fill {x0} -57 {z1} {x2} -57 {z2} stone",),
    "steps": ("fill {x0} -56 {z1} {x2} -56 {z2} grass_block", "fill {xa} -55 {z1} {x2} -55 {z2} grass_block", "fill {xb} -54 {z1} {x2} -54 {z2} grass_block"),
    "cliff": ("fill {x0} -60 {z1} {x2} -57 {z2} air",),
    "drop": ("fill {x0} -59 {z1} {x2} -57 {z2} air",),
    "ledge": ("fill {x0} -58 {z1} {x2} -57 {z2} air",),
    "pool": ("fill {x0} -58 {z1} {x2} -57 {z2} water",),
    "pen": ("fill {p1} -56 {q1} {p2} -56 {q2} oak_fence", "fill {r1} -56 {s1} {r2} -56 {s2} air"),
    "dark": ("fill {x0} -51 {z1} {x2} -51 {z2} stone",),
}


def prepare(context):
    field.prepare(context, ("Pos",))


def run(context):
    s = context.server
    s.setup("tick rate 500", "time set noon", "gamerule fallDamage false")

    def trial(kind, place):
        s.setup("?kill @e[type=!player]")
        s.step(25)
        s.setup("?kill @e[type=!player]")
        for x in range(-64, 64, 32):
            for z in range(-64, 64, 32):
                s.setup(f"?fill {x} -56 {z} {x + 31} -49 {z + 31} air", f"?fill {x} -61 {z} {x + 31} -57 {z + 31} grass_block")
        for i, (x, z) in enumerate(SPOTS):
            at = dict(x0=x + 1, x1=x - 8, x2=x + 8, z1=z - 8, z2=z + 8, xa=x + 4, xb=x + 7, p1=x - 3, p2=x + 3, q1=z - 3, q2=z + 3,
                      r1=x - 2, r2=x + 2, s1=z - 2, s2=z + 2)
            s.setup(*(line.format(**at) for line in PLACES[place]),
                    f'summon {kind} {x}.5 -56 {z}.5 {{PersistenceRequired:1b,Tags:["subject","a{i}"]}}')
        tracks = {}
        for row in field.measure(context, 2000)["rows"]:
            name = next(tag for tag in row["Tags"] if tag[0] == "a" and tag[1:].isdigit())
            frame = [round(v, 3) for v in row["Pos"]]
            known = tracks.setdefault(name, [])
            if not known or any(abs(a - b) > .002 for a, b in zip(frame, known[-1][1:])):
                known.append([row["t"], *frame])
        return tracks

    for kind in KINDS:
        for place in PLACES:
            context.case(f"{kind}, {place}", lambda: trial(kind, place))
