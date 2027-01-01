# SPDX-License-Identifier: AGPL-3.0-only
"""A body advancing on both tracks still has ordinary physics. A missing step
on the lit track alone means a refused departure consumed its turn. Watch the
sand landing and portal cooldown. Seed 1729, four copies of each trajectory.
"""
from probekit.crossing import light
from probekit.scene import body, passed, samples


def run(context):
    s = context.server
    s.setup("tick rate 100", "fill 0 59 0 14 59 16 stone")
    light(s, 2, 64, 6)

    def one(kind):
        s.setup("?kill @e[type=!player]", "?fill 1 60 7 13 62 15 air")
        for x, tag in ((3, "lit"), (11, "open")):
            sand = kind == "falling_block"
            extra = 'BlockState:{Name:"minecraft:sand"},Time:1' if sand else "pickup:0b"
            motion = "0d,-0.3d,0.25d" if sand else "0d,0d,0.55d"
            s.setup(f"summon {kind} {x}.5 65.5 {5.9 if sand else 4.5} {{Tags:[{tag}],Motion:[{motion}],{extra}}}")

        def read(t):
            return {tag: body(s, f"@e[tag={tag},limit=1]", "Pos Motion PortalCooldown inGround Time", optional=True)
                    for tag in ("lit", "open")}
        return {"ticks": samples(s, 23, read), "floor": [passed(row) for row in s.answers(
            [f"execute if block {x} 60 {z} sand" for x in (3, 11) for z in range(7, 16)], asking=True)]}
    for kind in ("arrow", "trident", "falling_block"):
        context.case(kind, lambda: [one(kind) for _ in range(4)])
