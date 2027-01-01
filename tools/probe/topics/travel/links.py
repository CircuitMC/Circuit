# SPDX-License-Identifier: AGPL-3.0-only
"""Which of several lit exits a search takes, and how far it looks. A lone exit at the limit
of the search and one block further separate the reach from the nearest distance. In the mixed
layouts all exits come from a fixed sequence, so the chosen one gives the order between height
and horizontal distance. The scale is read off new frames in an empty level: entry and exit
coordinates on both sides of zero. The Overworld trials begin with no frame within 160 blocks
of the target. `exits` are the lit frames of the other side: corner, axis, width and height. Seed 1729. A moved body alone says nothing, compare the corner of its gate.
"""
from random import Random

from probekit.gates import NETHER, bare, frame, through
from probekit.scene import load

START = (0, 64, 0, "x")


def run(context):
    s = context.server
    s.setup("tick rate 100")
    load(s, "the_nether", -48, -48, 47, 47)
    frame(s, *START)

    def lone(dx, y, dz, axis="x", size=(2, 3)):
        bare(s, 24)
        frame(s, dx, y, dz, axis, "the_nether", *size)
        return {"exits": [[dx, y, dz, axis, *size]], **through(s, START, span=max(4, *size))}
    for d in (14, 15, 16, 17, 18, -14, -15, -16, -17, -18):
        context.case(f"exit at x {d}", lambda: lone(d, 64, 0))
        context.case(f"exit at z {d}", lambda: lone(0, 64, d, "z"))
    for dx, dz in ((16, 16), (-16, -16), (17, 17)):
        context.case(f"exit at {dx} {dz}", lambda: lone(dx, 64, dz))
    for y in (1, 30, 100, 123):
        context.case(f"exit at height {y}", lambda: lone(3, y, 3))
    for size in ((2, 4), (3, 3), (4, 5), (7, 3), (2, 9), (12, 12)):
        context.case(f"exit of {size[0]} by {size[1]}", lambda: lone(2, 64, 2, size=size))
        context.case(f"exit of {size[0]} by {size[1]} along z", lambda: lone(2, 64, 2, "z", size))

    def mixed(i):
        bare(s, 24)
        draw, taken, exits = Random(100 + i), [], []
        while len(exits) < 5:
            x, y, z, axis = draw.randint(-18, 17), draw.randint(2, 120), draw.randint(-18, 17), draw.choice("xz")
            if i % 3 == 0:
                y = 64
            if all(abs(x - a) > 5 or abs(z - c) > 5 or abs(y - b) > 6 for a, b, c in taken):
                taken.append((x, y, z))
                exits.append([x, y, z, axis, 2, 3])
                frame(s, x, y, z, axis, "the_nether")
        return {"exits": exits, **through(s, START)}
    for i in range(30):
        context.case(f"mixed {i}", lambda: mixed(i))

    def equal(places):
        bare(s, 24)
        for x, y, z, axis in places:
            frame(s, x, y, z, axis, "the_nether")
        return {"exits": [[*place, 2, 3] for place in places], **through(s, START)}
    for name, places in {"east and west": ((6, 64, 0, "z"), (-6, 64, 0, "z")), "north and south": ((0, 64, -6, "x"), (0, 64, 6, "x")),
                         "above and below": ((0, 58, 0, "x"), (0, 70, 0, "x")), "beside and above": ((6, 64, 0, "z"), (0, 70, 0, "x")),
                         "beside and below": ((6, 64, 0, "z"), (0, 58, 0, "x"))}.items():
        context.case(f"equal {name}", lambda: equal(places))
        context.case(f"equal {name}, built in the other order", lambda: equal(places[::-1]))

    for x, z in ((8, 8), (7, 15), (17, -1), (-1, -8), (-9, -15), (-16, 20), (29, -12)):
        def scaled():
            frame(s, x, 80, z)
            bare(s, 24)
            return {"exits": [], **through(s, (x, 80, z, "x"))}
        context.case(f"from {x} {z}", scaled)

    # The way back scales up. The column of the target is far from every other frame.
    def back(at, exits=()):
        x, z = at
        bare(s, 24)
        for px, pz in exits:
            s.load(px - 16, pz - 16, px + 16, pz + 16)
            frame(s, px, 90, pz)
        load(s, "the_nether", x - 16, z - 16, x + 16, z + 16)
        frame(s, x, 64, z, level="the_nether")
        return {"exits": [[px, 90, pz, "x", 2, 3] for px, pz in exits],
                **through(s, (x, 64, z, "x"), turns=4, level="the_nether", to="overworld")}
    for i, d in enumerate((127, 128, 129)):
        context.case(f"back to an exit {d} east", lambda: back((100 + 50 * i, 100), ((800 + 400 * i + 8 + d, 804),)))
        context.case(f"back to an exit {d} north", lambda: back((100 + 50 * i, -100), ((800 + 400 * i + 8, -796 - d),)))
    for x, z in ((-100, 100), (-151, -101), (-202, 102)):
        context.case(f"back from {x} {z}", lambda: back((x, z)))
