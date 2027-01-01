# SPDX-License-Identifier: AGPL-3.0-only
"""A newly built frame and the landing identify the chosen height and side.
Reverse equal candidates to test creation order. On the way out compare x=120
with the actual border at 128 and Circuit's 48-block margin. A fast item tests
the separate 32-block relative offset. Seed 1729, eight fresh searches per
layout at the same site, alternating construction order. One border control.
If the summon clamps velocity, a separate displacement between contact and
departure still tests which position is used, provided transfer survives it.
"""
from probekit.crossing import crossing, light
from probekit.scene import load, passed, samples

NETHER = "execute in minecraft:the_nether run "


def run(context):
    s = context.server
    s.setup("tick rate 100")
    load(s, "the_nether", -32, -32, 31, 31)
    light(s, 0, 64, 0)

    def search(terrain, i):
        s.setup("?kill @e[tag=traveller]", *(f"?{NETHER}fill -19 {y} -19 19 {y+19} 19 air" for y in range(5, 125, 20)),
                NETHER + "fill -19 40 -19 19 40 19 stone")
        if terrain == "lava":
            s.setup(NETHER + "fill -19 41 -19 19 43 19 lava")
        elif terrain == "cavern":
            s.setup(NETHER + "fill -19 70 -19 19 74 19 stone")
        elif terrain == "steps":
            s.setup(NETHER + "fill -19 60 -19 -1 60 19 stone", NETHER + "fill 0 67 -19 19 67 19 stone")
        elif terrain == "ties":
            for x in ((-8, 6) if i % 2 else (6, -8)):
                light(s, x, 64, 0, "the_nether")
        s.setup("summon cow 0.5 64.25 0.4 {NoAI:1b,Tags:[traveller],Rotation:[33f,0f]}")
        result = samples(s, 5, lambda t: crossing(s, "traveller"))
        # Record the portal cells beside the arrival, including the frame direction.
        pos = result[-1][1].get("the_nether", {}).get("Pos")
        cells = []
        if pos:
            import math
            x, y, z = map(math.floor, pos)
            points = [(a, b, c, axis) for a in range(x-2, x+3) for c in range(z-2, z+3)
                      for b in range(y-1, y+4) for axis in ("x", "z") if a == x or c == z]
            rows = s.answers([f"execute in minecraft:the_nether if block {a} {b} {c} nether_portal[axis={axis}]"
                              for a, b, c, axis in points], asking=True)
            cells = [point for point, row in zip(points, rows) if passed(row)]
        return {"course": result, "exit": cells}

    for terrain in ("lava", "cavern", "steps", "ties"):
        context.case(terrain, lambda: [search(terrain, i) for i in range(8)])

    def fast():
        light(s, 0, 64, 0, "the_nether")
        s.setup('summon item 1.5 65 0.5 {Tags:[fast],Item:{id:"minecraft:apple",count:1},Motion:[0d,0d,40d]}')
        return samples(s, 4, lambda t: crossing(s, "fast"))
    context.case("fast across plane", fast)

    def offset(z):
        s.load(0, -48, 15, 47)
        s.setup("?kill @e[tag=fast]", 'summon item 1.5 65 0.5 {Tags:[fast],Item:{id:"minecraft:apple",count:1}}')
        contact = samples(s, 1, lambda t: crossing(s, "fast"))
        s.setup(f"?tp @e[tag=fast] 1.5 65 {z + .5}")
        return [contact, samples(s, 3, lambda t: crossing(s, "fast"))]
    for z in (-40, -32, -31, 31, 32, 40):
        context.case(f"moved by {z}", lambda: offset(z))

    def edge():
        s.load(64, -16, 127, 15)
        s.setup("worldborder set 256")
        for x in (74, 120):
            light(s, x, 64, 0)
        light(s, 14, 64, 0, "the_nether")
        s.setup(NETHER + "summon pig 15.0 64.25 0.4 {NoAI:1b,Tags:[edge]}")
        return samples(s, 6, lambda t: crossing(s, "edge"))
    context.case("narrow border", edge)
