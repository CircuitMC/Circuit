# SPDX-License-Identifier: AGPL-3.0-only
"""Zombies and their kin on the way to turtle eggs, seed 2718, nine places 64 blocks apart at midnight.
Each creature has the path [turn, x, y, z, body yaw] in "paths", one entry where it changed by more than .002.
"eggs" has each nest's place from its creature and [turn, whether it is there] where that changed.
"seen" has the sounds and events that a viewer above the middle place got, with their turns.
From "distances", "heights" and "order" read which nest is taken, from "eggs" the time at a nest,
from "later" and "two nests" how long a creature waits before it looks again,
from "griefing off", "watched", "covered" and the other kinds what stops them.
"""
from probekit import field

SPOTS = [(x, z) for x in (-64, 0, 64) for z in (-64, 0, 64)]
NEST = "turtle_egg[eggs=4]"


def prepare(context):
    field.prepare(context, ("Pos", "Rotation"), events=True, extra=(
        "execute if entity @s[type=marker] at @s if block ~ ~ ~ turtle_egg run data modify storage field:tmp r.egg set value 1b",))


def run(context):
    s = context.server
    alice = s.join("alice")
    s.setup("tick rate 500", "time set midnight", "?effect give alice resistance infinite 4 true")

    def trial(places, ticks=2400, kind="zombie", extra="IsBaby:0b", alice_at=None, griefing=True, egg=NEST, later=0):
        """For each place the offsets of the nests from the creature, and what else is built there."""
        s.setup("?kill @e[type=!player]")
        for x in range(-96, 96, 32):
            for z in range(-96, 96, 32):
                s.setup(f"?fill {x} -60 {z} {x + 31} -50 {z + 31} air", f"?fill {x} -64 {z} {x + 31} -61 {z + 31} stone")
        s.rules(mob_griefing=griefing)
        if alice_at:
            s.setup("gamemode survival alice", f"tp alice {alice_at[0]} -60 {alice_at[1]}")
        else:
            s.setup("gamemode spectator alice", "tp alice 1.5 -56 1.5")
        s.step(20)
        for i, ((x, z), (nests, build)) in enumerate(zip(SPOTS, places)):
            for line in build:
                a, b, c, d, e, f, block = line
                s.setup(f"fill {x + a} {b - 60} {z + c} {x + d} {e - 60} {z + f} {block}")
            for j, (dx, dy, dz) in enumerate(nests):
                if not later:
                    s.setup(f"setblock {x + dx} {dy - 60} {z + dz} {egg}")
                s.setup(f'summon marker {x + dx} {dy - 60} {z + dz} {{Tags:["subject","e{i}_{j}"]}}')
            s.setup(f'summon {kind} {x}.5 -60 {z}.5 {{{extra},PersistenceRequired:1b,Silent:1b,Tags:["subject","a{i}"]}}')
        actions = {later: (f"execute at @e[type=marker,tag=subject] run setblock ~ ~ ~ {egg}",)} if later else None
        result = field.measure(context, ticks, viewers=(alice,), actions=actions)
        paths, eggs = {}, {}
        for row in result["rows"]:
            name = next(tag for tag in row["Tags"] if tag[-1].isdigit())
            if name[0] == "e":
                place, _, number = name[1:].partition("_")
                known = eggs.setdefault(name, [list(places[int(place)][0][int(number)])])
                there = bool(row.get("egg"))
                if len(known) == 1 or known[-1][1] != there:
                    known.append([row["t"], there])
                continue
            frame = [*(round(v, 3) for v in row["Pos"]), round(row["Rotation"][0], 1)]
            known = paths.setdefault(name, [])
            if not known or any(abs(a - b) > .002 for a, b in zip(frame, known[-1][1:])):
                known.append([row["t"], *frame])
        return {"paths": paths, "eggs": eggs, "seen": [p for p in result["alice"] if p[1] in ("world_event", "sound_effect", "entity_status")]}

    def nest(*places, build=()):
        return places, build

    def stair(height):
        """A nest 8 blocks away, `height` above the floor, with steps or a pit of steps down to it."""
        if height > 0:
            return nest((8, height, 0), build=[(8 - i, 0, -1, 9, height - 1 - i, 1, "stone") for i in range(height)])
        depth = -height
        return nest((8, height, 0), build=[(9 - depth + i, -1 - i, -1, 9, -1 - i, 1, "air") for i in range(depth)])

    near = [nest((4, 0, 0))] * 9
    for name, (ax, az) in {"east": (1, 0), "south": (0, 1), "west": (-1, 0)}.items():
        context.case(f"distances {name}", lambda: trial([nest((ax * d, 0, az * d)) for d in (5, 10, 15, 20, 22, 23, 24, 25, 28)]))
    context.case("diagonals", lambda: trial([nest((a, 0, b)) for a, b in ((10, 10), (16, 16), (17, 17), (20, 20), (23, 23), (24, 24), (23, 10), (24, 10), (25, 10))]))
    context.case("heights", lambda: trial([stair(h) for h in (1, 2, 3, 4, 5, -1, -2, -3, 0)]))
    context.case("depths", lambda: trial([stair(h) for h in (-4, -3, -4, -4, -3, -4, -4, -4, 2)]))
    context.case("order", lambda: trial([nest(*p) for p in (
        ((3, 0, 0), (0, 0, 3)), ((-3, 0, 0), (0, 0, 3)), ((3, 0, 3), (3, 0, 0)), ((3, 0, -3), (3, 0, 3)), ((0, 0, -3), (0, 0, 3)), ((-3, 0, 3), (3, 0, 0)),
        ((3, 0, 1), (3, 0, -2)), ((1, 0, 3), (-2, 0, 3)), ((3, 0, 2), (2, 0, -3)))], 400))
    step = lambda x, y: (x, 0, 0, x, y - 1, 0, "stone")
    context.case("order of heights", lambda: trial([nest(*p, build=b) for p, b in (
        (((2, 1, 0), (-8, 0, 0)), [step(2, 1)]), (((2, 1, 0), (-2, 0, 0)), [step(2, 1)]), (((8, 1, 0), (-2, 0, 0)), [step(8, 1)]),
        (((2, 2, 0), (-8, 0, 0)), [step(2, 2), (1, 0, 0, 1, 0, 0, "stone")]), (((3, -1, 0), (-8, 0, 0)), [(2, -1, 0, 3, -1, 0, "air")]),
        (((3, -1, 0), (-8, 1, 0)), [(2, -1, 0, 3, -1, 0, "air"), step(-8, 1)]), (((8, -1, 0), (-2, 1, 0)), [(7, -1, 0, 8, -1, 0, "air"), step(-2, 1)]),
        (((3, -1, 0), (-3, 1, 0)), [(2, -1, 0, 3, -1, 0, "air"), step(-3, 1)]), (((3, -2, 0), (-3, 2, 0)), [(1, -1, 0, 3, -1, 0, "air"), (2, -2, 0, 3, -2, 0, "air"), step(-3, 2), step(-2, 1)]))], 400))
    context.case("out of reach", lambda: trial([nest((4, 2, 0), build=[(4, 0, 0, 4, 1, 0, "oak_fence")]), nest((4, 1, 0), build=[(4, 0, 0, 4, 0, 0, "oak_fence")]),
                                               nest((6, 0, 0), build=[(4, 0, -2, 8, 2, 2, "glass"), (5, 0, -1, 7, 2, 1, "air")]),
                                               nest((6, 0, 0), (-12, 0, 0), build=[(4, 0, -2, 8, 2, 2, "glass"), (5, 0, -1, 7, 2, 1, "air")]),
                                               nest((4, 0, 0), build=[(4, -1, 0, 4, -1, 0, "magma_block")]), nest((4, 0, 0), build=[(2, -1, -4, 3, -1, 4, "air")]),
                                               nest((4, 0, 0), build=[(-2, 0, -2, 2, 2, 2, "glass"), (-1, 0, -1, 1, 2, 1, "air")]), nest((1, 0, 0)), nest((0, 0, 0))]))
    for number in range(4):
        context.case(f"later {number}", lambda: trial([nest((6, 0, 0))] * 9, 1000, later=100 + number))
    context.case("single eggs", lambda: trial(near, 400, egg="turtle_egg[eggs=1,hatch=2]"))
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
