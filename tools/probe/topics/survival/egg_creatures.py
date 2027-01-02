# SPDX-License-Identifier: AGPL-3.0-only
"""Forty-nine creatures of one kind, each on its own block: fields and eggs under falls and under feet.

Losses are random: compare the counts with a share of the forty-nine. Creatures are slowed to a
stop, so that they stay on their block. A row counts the blocks by the eggs that are left.
"""
from probekit.survival import Trial

KINDS = ("cow", "zombie", "husk", "zombified_piglin", "drowned", "skeleton", "villager", "chicken", "pig", "turtle", "bat", "fox",
         "rabbit", "iron_golem", "armor_stand")
COUNT = 7


def run(context):
    server = context.server
    trial = Trial(context, "alice", rate=200)
    server.setup("tp alice 0 -40 0", "gamemode spectator alice", "gamerule doMobLoot false", "gamerule mobGriefing true",
                 "gamerule doDaylightCycle false", "time set midnight")
    places = [(4 * i - 12, 4 * j - 12) for i in range(COUNT) for j in range(COUNT)]

    def drop(kind, block, height, turns):
        server.setup("?kill @e[type=!player]", "?fill -14 -60 -14 14 -50 14 air")
        for x, z in places:
            server.setup(f"setblock {x} -60 {z} {block}")
        server.step(2)
        slow = '{id:"minecraft:movement_speed",base:0d},{id:"minecraft:max_health",base:200d}'
        for x, z in places:
            server.setup(f"summon {kind} {x + .5} {-60 + height} {z + .5} "
                         f"{{Silent:1b,PersistenceRequired:1b,Health:200f,attributes:[{slow}]}}")
        rows = []
        for turn in turns:
            server.step(turn)
            kept = []
            for state in ("farmland",) if block == "farmland" else [f"turtle_egg[eggs={n}]" for n in (1, 2, 3, 4)]:
                found = [server.ask(f"execute if block {x} -60 {z} {state}") for x, z in places]
                kept.append(sum("Test passed" in "".join(answer) for answer in found))
            rows.append(kept)
        return rows

    for kind in KINDS:
        # Two blocks take nine turns, and the rest of the first row is time on the eggs.
        context.case(f"eggs, {kind} falls", lambda: drop(kind, "turtle_egg[eggs=4]", 2.4375, (10, 100)))
        context.case(f"eggs, {kind} stands", lambda: drop(kind, "turtle_egg[eggs=4]", .4375, (4, 100)))
    for kind in ("cow", "zombie", "chicken", "fox", "iron_golem"):
        context.case(f"field, {kind} falls one block", lambda: drop(kind, "farmland", 1.9375, (12,)))
        context.case(f"field, {kind} falls three quarters", lambda: drop(kind, "farmland", 1.6875, (12,)))
