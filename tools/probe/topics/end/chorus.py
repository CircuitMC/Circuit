# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 54. Four flowers and sixteen in dense rooms, using only the starting actions,
speed and length of the recorded layouts. Repeat the two layouts three times. Client
changes compare the branching and growth course, not intermediate writes or RNG draws.

32 eats per surface. Position and remaining fruit distinguish a refused use from an
unsuccessful teleport. Water, slab and empty-side destinations show which candidates
must be filtered. A fully loaded margin leaves the unloaded-column question open.
"""
from pathlib import Path

from probekit import encounter

GROWTH = Path(__file__).resolve().parents[4] / "tests/fixtures/growth"


def layout(name):
    source = sorted(GROWTH.glob(f"*/chorus_{name}.ctrace"))[0]
    commands = []
    for line in source.read_text().splitlines():
        if line.startswith("at 0 set "):
            commands.append("setblock " + line.removeprefix("at 0 set "))
        elif line.startswith("ticks "):
            ticks = int(line.split()[1])
        elif line.startswith("gamerule randomTickSpeed "):
            speed = int(line.split()[2])
    return commands, ticks, speed


def prepare(context):
    files = {f"function:watch/{name}.mcfunction": "\n".join(layout(name)[0]) + "\n" for name in ("growth", "dense")}
    encounter.prepare(context, files=files, checks={"west": "if loaded 8 -60 8", "east": "if loaded 16 -60 8"})


def run(context):
    watch = encounter.Watch(context)
    server = context.server

    def grow(name):
        _, ticks, speed = layout(name)
        server.setup("?fill 0 0 0 31 29 31 air", "?fill 0 30 0 15 110 15 air",
                     "tp alice 15.5 40 16.5", f"function watch:{name}")
        server.step(4)
        watch.discard()
        server.rules(random_tick_speed=speed)
        try:
            return watch.take(ticks)
        finally:
            server.rules(random_tick_speed=0)

    server.setup("gamemode spectator alice")
    for n in range(3):
        for name in ("growth", "dense"):
            context.case(f"{name} {n+1}", lambda: grow(name))

    def eat():
        server.setup("tp alice 15.5 -60 8.5", "item replace entity alice weapon.mainhand with chorus_fruit 2")
        server.step(24)
        watch.discard()
        watch.players["alice"].use(0, 0)
        return watch.take(44)

    server.setup("gamemode survival alice")
    for ground in ("stone", "water", "stone_slab", "air"):
        server.setup("?fill 16 -63 -2 25 -60 18 air", f"?fill 16 -61 -2 25 -61 18 {ground}")
        for n in range(32):
            context.case(f"{ground} {n+1}", eat)
