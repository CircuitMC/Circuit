# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 56. Two mounted exits with solo controls on a constructed End portal, then
two fresh gateway pairs and a tied-height control. No dependence on a previous victory.

Correlate credits, dimension, passenger packets and anchor charges before and after the
respawn request. Remaining mounted at the source means a refused transfer. For each outer
path compare the exit coordinates, first pearl owner landing, return block and next landing
after restart. A missing link differs from a link to an unexpected shelf or a consumed pearl.
"""
from probekit import ProbeError, encounter
from probekit.end import END

NETHER = "execute in the_nether run "


def prepare(context):
    encounter.prepare(context, "oak_boat ender_pearl item",
                      blocks={"east": "the_end in 96 75 0", "west": "the_end in -96 75 0",
                              "tie": "the_end in 96 75 16"},
                      checks={f"charges{i}": f"in the_nether if block 8 80 8 respawn_anchor[charges={i}]"
                              for i in range(5)})


def run(context):
    watch = encounter.Watch(context)
    server = context.server
    server.setup("gamemode spectator bob", "effect give alice resistance infinite 4 true",
                 NETHER + "forceload add 0 0", END + "forceload add 320 0")
    encounter.loaded(server, "the_nether", 0, 0, 15, 15)
    encounter.loaded(server, "the_end", 320, 0, 327, 7)
    server.setup(NETHER + "fill 3 79 3 13 79 13 obsidian", "?" + NETHER + "fill 3 80 3 13 84 13 air",
                 NETHER + "setblock 8 80 8 respawn_anchor[charges=4]", END + "fill 320 63 0 327 63 7 obsidian")
    encounter.travel(watch, "alice", "the_nether", "8.5 80 10.5")
    watch.players["alice"].use_on(8, 80, 8)
    context.case("anchor", lambda: watch.take(8, chat=True))

    def exit_portal(mounted):
        server.setup("?" + END + "fill 320 64 0 327 67 7 air", "?kill @e[type=oak_boat]")
        for name, x in (("alice", 323), ("bob", 326)):
            encounter.travel(watch, name, "the_end", f"{x}.5 64 3.5")
        if mounted:
            server.setup(END + "summon oak_boat 323.5 64 3.5", "ride alice mount @e[type=oak_boat,limit=1]")
        result = {"before": watch.take(6)}
        server.setup(END + "fill 322 64 2 324 64 4 end_portal")
        result["portal"] = watch.take(18)
        watch.respawn("alice")
        result["return"] = watch.take(20)
        server.setup("?ride alice dismount")
        return result

    for i, mode in enumerate((True, False, True, False)):
        context.case(f"return {i+1} mounted {mode}", lambda: exit_portal(mode))

    server.rules(command_blocks_changed=6000000)
    server.setup(END + "forceload add -96 0 96 16",
                 END + "forceload add 768 -32 1311 31", END + "forceload add -1312 -32 -769 31")
    encounter.loaded(server, "the_end", -96, 0, 96, 16)

    def gateway(side, x):
        low = 768 if x > 0 else -1312
        encounter.loaded(server, "the_end", low, -32, low+543, 31)
        server.setup(END + f"fill {low} 0 -32 {low+543} 127 31 air")
        if x > 0:
            server.setup(END + "fill 1024 70 0 1039 70 15 end_stone")
        server.setup(END + f"setblock {x} 75 0 end_gateway", END + f"setblock {x} 75 4 obsidian")
        encounter.travel(watch, "alice", "the_end", f"{x+.5} 76 4.5")
        encounter.travel(watch, "bob", "the_end", f"{x+.5} 78 4.5")
        owner = encounter.uuid(server, "alice")
        server.setup(END + f"summon ender_pearl {x+.5} 75.25 0.5 {{Owner:{owner},NoGravity:1b}}")
        result = {"pearl": watch.take(80)}
        destination = result["pearl"]["frames"][-1].get(side, {}).get("exit_portal")
        if not destination:
            raise ProbeError("pearl left no exit coordinates")
        a, b, c = destination
        result["return gate"] = server.ask(END + f"data get block {a} {b} {c}")
        server.setup(END + f"tp alice {a+.5} {b} {c+.5}")
        result["back"] = watch.take(70)
        watch.restart()
        server.setup(END + f"tp alice {x+.5} 75 0.5")
        result["reloaded"] = watch.take(64)
        return result

    context.case("east island", lambda: gateway("east", 96))
    context.case("west empty", lambda: gateway("west", -96))

    def tie():
        server.setup(END + "setblock 1027 100 8 end_stone", END + "setblock 1033 100 8 end_stone",
                     END + "setblock 96 75 16 end_gateway{exit_portal:[I;1030,96,8],ExactTeleport:0b}",
                     END + "tp alice 96.5 75 16.5")
        return watch.take(40)
    context.case("equal heights", tie)
