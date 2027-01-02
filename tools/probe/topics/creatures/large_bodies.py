# SPDX-License-Identifier: AGPL-3.0-only
"""A cow of scale 1 inside the box of a cow of scale 16 (7.2 blocks to each side), 1.5, 3, 5 and 6.5 blocks from its middle, and a snowball
and an arrow that fly into that box. One subject per case, positions and motions of 12 turns."""
from probekit import field


def prepare(context):
    field.prepare(context, ("Pos", "Motion", "Health"))


def run(context):
    s = context.server
    s.setup("tick rate 200", "time set noon")
    large = "summon cow 0.5 -60 0.5 {{PersistenceRequired:1b,Silent:1b,Tags:[\"large\"{tag}],attributes:[{{id:\"minecraft:scale\",base:16d}}{speed}]}}"
    still = ",{id:\"minecraft:movement_speed\",base:0d}"

    def trial(*lines):
        s.setup("?kill @e[type=!player]")
        s.step(25)
        s.setup("?kill @e[type=!player]", *lines)
        return [[row["t"], row["Tags"], row["Pos"], row["Motion"], row.get("Health")] for row in field.measure(context, 12)["rows"]]

    for away in (1.5, 3, 5, 6.5):
        for order in ("large first", "small first"):
            small = f"summon cow {.5 + away} -60 0.5 {{PersistenceRequired:1b,Tags:[\"subject\"]}}"
            body = large.format(tag="", speed=still)
            context.case(f"cow {away}, {order}", lambda: trial(*((body, small) if order == "large first" else (small, body))))
    for kind in ("arrow", "snowball"):
        context.case(f"{kind} into it", lambda: trial(large.format(tag=",\"subject\"", speed=still),
                     f"summon {kind} 12.5 -56 0.5 {{Motion:[-1.5d,0d,0d],Tags:[\"subject\"]}}"))
