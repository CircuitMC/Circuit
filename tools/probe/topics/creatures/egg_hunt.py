# SPDX-License-Identifier: AGPL-3.0-only
"""Zombies and their kin on the way to turtle eggs, seed 2718, nine places 64 blocks apart at midnight.
Each creature has the path [turn, x, y, z, body yaw] in "paths", one entry where it changed by more than .002.
"seen" has what a far viewer got: every block change, break particle and sound with its turn.
From "distances" and "heights" read how far a nest is noticed, from the turns at the nest the time per egg,
from "griefing off", "watched", "covered" and the other kinds what stops them.
"""
from probekit import field

SPOTS = [(x, z) for x in (-64, 0, 64) for z in (-64, 0, 64)]
NEST = "turtle_egg[eggs=4]"


def prepare(context):
    field.prepare(context, ("Pos", "Rotation"), events=True)


def run(context):
    s = context.server
    alice = s.join("alice")
    s.setup("tick rate 500", "time set midnight", "?effect give alice resistance infinite 4 true")

    def trial(places, ticks=2400, kind="zombie", extra="IsBaby:0b", alice_at=None, griefing=True):
        """For each place the offsets of the nests from the creature, and what else is built there."""
        s.setup("?kill @e[type=!player]")
        for x in range(-96, 96, 32):
            for z in range(-96, 96, 32):
                s.setup(f"?fill {x} -60 {z} {x + 31} -50 {z + 31} air", f"?fill {x} -64 {z} {x + 31} -61 {z + 31} stone")
        s.rules(mob_griefing=griefing)
        if alice_at:
            s.setup("gamemode survival alice", f"tp alice {alice_at[0]} -60 {alice_at[1]}")
        else:
            s.setup("gamemode spectator alice", "tp alice 0 -20 0")
        s.step(20)
        for i, ((x, z), (nests, build)) in enumerate(zip(SPOTS, places)):
            for line in build:
                a, b, c, d, e, f, block = line
                s.setup(f"fill {x + a} {b - 60} {z + c} {x + d} {e - 60} {z + f} {block}")
            for dx, dy, dz in nests:
                s.setup(f"setblock {x + dx} {dy - 60} {z + dz} {NEST}")
            s.setup(f'summon {kind} {x}.5 -60 {z}.5 {{{extra},PersistenceRequired:1b,Silent:1b,Tags:["subject","a{i}"]}}')
        result = field.measure(context, ticks, viewers=(alice,))
        paths = {}
        for row in result["rows"]:
            name = next(tag for tag in row["Tags"] if tag[1:].isdigit())
            frame = [*(round(v, 3) for v in row["Pos"]), round(row["Rotation"][0], 1)]
            known = paths.setdefault(name, [])
            if not known or any(abs(a - b) > .002 for a, b in zip(frame, known[-1][1:])):
                known.append([row["t"], *frame])
        kept = ("block_change", "multi_block_change", "world_event", "sound_effect")
        return {"paths": paths, "seen": [p for p in result["alice"] if p[1] in kept]}

    def nest(*places, build=()):
        return places, build

    def stair(height):
        """A nest 8 blocks away, `height` above the floor, with steps or a pit of steps down to it."""
        if height > 0:
            return nest((8, height, 0), build=[(8 - i, 0, -1, 9, height - 1 - i, 1, "stone") for i in range(height)])
        depth = -height
        return nest((8, height, 0), build=[(9 - depth + i, -1 - i, -1, 9, -1 - i, 1, "air") for i in range(depth)])

    near = [nest((3, 0, 0))] * 9
    for name, (ax, az) in {"east": (1, 0), "south": (0, 1), "west": (-1, 0)}.items():
        context.case(f"distances {name}", lambda: trial([nest((ax * d, 0, az * d)) for d in (5, 10, 15, 20, 22, 23, 24, 25, 28)]))
    context.case("diagonals", lambda: trial([nest((a, 0, b)) for a, b in ((10, 10), (16, 16), (17, 17), (20, 20), (23, 23), (24, 24), (23, 10), (24, 10), (25, 10))]))
    context.case("heights", lambda: trial([stair(h) for h in (1, 2, 3, 4, 5, -1, -2, -3, 0)]))
    context.case("two nests", lambda: trial([nest((a, 0, 0), (-b, 0, 0)) for a, b in ((4, 6), (6, 4), (5, 5), (3, 12), (12, 3), (8, 9), (9, 8), (2, 20), (20, 2))]))
    context.case("covered", lambda: trial([nest((6, 0, 0), build=b) for b in (
        [(6, 1, 0, 6, 1, 0, "stone")], [(6, 1, 0, 6, 1, 0, "glass")], [(6, 1, 0, 6, 1, 0, "oak_slab[type=top]")], [(6, 2, 0, 6, 2, 0, "stone")],
        [(6, 1, 0, 6, 1, 0, "cobweb")], [(5, 0, -1, 7, 2, 1, "stone")], [(5, 0, -1, 7, 0, 1, "oak_fence")], [(6, -1, 0, 6, -1, 0, "sand")], [(4, 0, -4, 4, 2, 4, "stone")])]))
    for kind in ("zombie", "husk", "drowned", "zombified_piglin", "zombie_villager"):
        context.case(f"{kind} near", lambda: trial(near, 1200, kind))
        context.case(f"baby {kind} near", lambda: trial(near, 1200, kind, "IsBaby:1b"))
    context.case("skeleton near", lambda: trial(near, 1200, "skeleton", "LeftHanded:0b"))
    context.case("griefing off", lambda: trial(near, 1200, griefing=False))
    context.case("without leave to take items", lambda: trial(near, 1200, extra="IsBaby:0b,CanPickUpLoot:0b"))
    context.case("watched", lambda: trial(near, 1200, alice_at=(-5.5, 0.5)))
