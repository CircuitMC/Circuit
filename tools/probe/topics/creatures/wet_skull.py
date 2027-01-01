# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 53. Eight lanes, ordinary and blue, with and without a living owner or unloading.

The first resumed velocity distinguishes retained immersion from a dry first step. Match
Owner, UUID, position and cooldown across the gate. A skull lost only with a shooter points
to owner resolution. Treat 'loaded' throughout, impact before suspension and no portal entry
as distinct inconclusive outcomes. Both gates face the same way as in nether_arrivals.
"""
from probekit import encounter


def prepare(context):
    encounter.prepare(context, "wither wither_skull",
                      checks={"loaded": "if loaded 8 64 -24", "gate": "if block 8 64 0 nether_portal",
                              "arrived": "in the_nether positioned 1 64 0 if entity @e[type=wither_skull,distance=..32]"})


def run(context):
    watch = encounter.Watch(context)
    server = context.server
    server.setup("gamemode spectator alice", "tp alice 8.5 67 -24.5",
                 "execute in the_nether run forceload add -16 -16 31 31")
    encounter.loaded(server, "the_nether", -16, -16, 31, 31)
    server.setup("fill 7 63 0 10 67 0 obsidian", "fill 8 64 0 9 66 0 nether_portal[axis=x]",
                 "?execute in the_nether run fill -3 63 -4 7 70 16 air",
                 "execute in the_nether run fill 0 63 0 4 68 0 obsidian",
                 "execute in the_nether run fill 1 64 0 3 67 0 nether_portal[axis=x]",
                 "fill 7 63 -32 9 66 -2 glass hollow", "fill 8 64 -31 8 65 -3 water",
                 "fill 8 64 -2 8 65 -2 oak_wall_sign[facing=east]")

    def shot(blue, owned, unload):
        watch.clear("tp alice 8.5 67 -24.5")
        if owned:
            server.setup("summon wither 12.5 64 -28.5 {NoAI:1b,NoGravity:1b,UUID:[I;1,2,3,4]}")
        owner = ",Owner:[I;1,2,3,4]" if owned else ""
        server.setup(f"summon wither_skull 8.5 64.25 -28.5 {{Motion:[0d,0d,0.4d],dangerous:{int(blue)}b,"
                     f"acceleration_power:0.05d{owner}}}")
        result = {"wet": watch.take(8)}
        if unload:
            server.setup("forceload remove all", "tp alice 800.5 -60 800.5")
            watch.players["alice"].look(0, 0)
            result["away"] = watch.take(160)
            server.load(-16, -48, 31, 31)
            server.setup("tp alice 8.5 67 -24.5")
        result["flight"] = watch.take(200)
        return result

    for blue in (False, True):
        for owned in (False, True):
            for unload in (False, True):
                context.case(f"blue {blue} owner {owned} unload {unload}", lambda: shot(blue, owned, unload))
