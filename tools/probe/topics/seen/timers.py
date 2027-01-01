# SPDX-License-Identifier: AGPL-3.0-only
"""Follow eight animals of each species together on seed zero. Repeated metadata with
the same key and value marks a refresh independent of state changes. Compare the first
viewer with entry during the interval. Use observed eggs, poses and airborne positions
to select successful trials. Animals that never start are censored.
"""
from probekit.views import BODY, BLOCK, View, check

KEEP = BODY | BLOCK | {"entity_velocity", "sync_entity_position", "rel_entity_move"}


def run(context):
    server, view = context.server, View(context)
    a, b = server.join("alice"), server.join("bob")
    server.setup("tick rate 200", "gamemode spectator @a", "tp alice 0.5 -56 0.5", "time set 18000")
    server.step(4)

    def trial(kind, ticks):
        server.setup("?kill @e[type=!player]", "tp bob 200.5 -56 0.5", "?fill -16 -60 -16 15 -55 15 air",
                     "?fill -16 -61 -16 15 -61 15 sand")
        server.step(22)
        if kind == "axolotl":
            server.setup("fill -14 -60 -14 14 -58 14 glass", "fill -13 -60 -13 13 -59 13 water",
                         "summon drowned 0.5 -60 0.5 {NoAI:1b}")
        if kind == "goat":
            for x in range(-12, 13, 4):
                server.setup(f"fill {x} -60 -12 {x + 1} -59 12 stone")
        view.both((a, b), KEEP)
        for i in range(8):
            x, z = 6 * (i % 4) - 9, 10 * (i // 4) - 5
            if kind == "goat":
                x = (-10, -2, 2, 10)[i % 4]  # open lanes between the two-wide obstacles
            data = ""
            if kind == "turtle":
                data = (f",has_egg:1b,home_pos:[I;{x},-60,{z}]" if context.version.form("turtle_nest") == "vector"
                        else f",HasEgg:1b,HomePosX:{x},HomePosY:-60,HomePosZ:{z}")
            server.setup(f'summon {kind} {x + .5} -60 {z + .5} {{PersistenceRequired:1b,Tags:["wild"]{data}}}')
        events = []
        for tick in range(ticks):
            if tick in (5, 65) and kind == "axolotl":
                server.ask("execute as @e[type=axolotl] run damage @s 5 mob_attack by @e[type=drowned,limit=1]")
            if tick == 12:
                server.setup("tp bob 0.5 -56 0.5")
                b.look(0, 60)
            server.step()
            one, two = view.read(a, KEEP), view.read(b, KEEP) if tick >= 12 else []
            if one or two:
                events.append([tick, one, two])
            if kind == "goat":
                # The highest obstacle is two blocks high. Only kill above its top.
                killed = server.ask("execute as @e[type=goat] at @s if entity @s[y=-56.5,dy=8] run kill @s")
                if killed:
                    events.append([tick, killed])
        return {"events": events, **check(server, "execute as @e[tag=wild] run data get entity @s Pos")}

    for mob, ticks in (("turtle", 360), ("axolotl", 300), ("goat", 900)):
        context.case(mob, lambda: trial(mob, ticks))
