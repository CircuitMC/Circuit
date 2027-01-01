# SPDX-License-Identifier: AGPL-3.0-only
"""Which column a new frame in the Overworld takes. The target is eight times the place of the body in the
Nether, so a part of a block there is a whole block here. Flat ground everywhere: the frame stands on the
target itself once the server has loaded the place, and beside it where the search is the first to read it. The
cases at a corner tell whether that holds for every column of chunks or only for the first. Each trial starts 200 blocks from the last one, so no old frame
is within reach. Compare `gate.corner` with eight times the entry, along the frame and across it. Seed 1729.
"""
from probekit.gates import frame, opening
from probekit.crossing import crossing
from probekit.scene import load


def run(context):
    s = context.server
    s.setup("tick rate 100")
    places = ((50 * (i % 20) + 100, 50 * (i // 20) + 100) for i in range(200))

    def back(axis, along, across=.5, kind="cow", sign=1, warm=False, odd=(0, 0)):
        x, z = next(places)
        x, z = sign * x + odd[0], sign * z + odd[1]
        load(s, "the_nether", x - 16, z - 16, x + 16, z + 16)
        if warm == "east":
            load(s, "overworld", 8 * x + 16, 8 * z)
        elif warm:
            load(s, "overworld", 8 * x - 32, 8 * z - 32, 8 * x + 32, 8 * z + 32)
        frame(s, x, 64, z, axis, "the_nether")
        a, c = (x + along, z + across) if axis == "x" else (x + across, z + along)
        s.setup(f"execute in minecraft:the_nether run summon {kind} {a:.3f} 64.25 {c:.3f} "
                "{NoAI:1b,NoGravity:1b,Tags:[traveller],Rotation:[33f,0f]}")
        s.step(4)
        seen = crossing(s, "traveller").get("overworld")
        gate = opening(s, "overworld", seen["Pos"]) if seen else None
        s.setup("?kill @e[tag=traveller]")
        return {"entry": [x, 64, z, axis], "from": [a, 64.25, c], "body": seen, "gate": gate}
    for axis in "xz":
        for along in (.6, .8, .9, 1, 1.1, 1.2, 1.3, 1.4, 1.5, 1.55):
            context.case(f"{along} along {axis}", lambda: back(axis, along))
        for across in (.3, .45, .6, .7):
            context.case(f"{across} across {axis}", lambda: back(axis, 1, across))
        context.case(f"1 along {axis}, both negative", lambda: back(axis, 1, sign=-1))
        context.case(f"1.5 along {axis}, both negative", lambda: back(axis, 1.5, sign=-1))
        context.case(f"1.5 along {axis}, the ground is there before", lambda: back(axis, 1.5, warm=True))
        context.case(f"a marker 1.5 along {axis}", lambda: back(axis, 1.5, kind="minecart"))
        context.case(f"a small body 1.5 along {axis}", lambda: back(axis, 1.5, kind="silverfish"))
    # 8 * (101 + .9) is the last column of its chunk.
    context.case("last column in x", lambda: back("x", .9, odd=(1, 0)))
    context.case("last column in z", lambda: back("x", 1, .9, odd=(0, 1)))
    context.case("last column in both", lambda: back("x", .9, .9, odd=(1, 1)))
    context.case("last column in both, z", lambda: back("z", .9, .9, odd=(1, 1)))
    context.case("last column in x, the next chunk is there before", lambda: back("x", .9, odd=(1, 0), warm="east"))
    context.case("first column in both", lambda: back("x", 1, .05, odd=(1, 0)))
