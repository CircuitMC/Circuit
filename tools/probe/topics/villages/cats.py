# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718. Eight 2400-turn windows per bed count, cat count and player distance before and
after verified unload. Only compare occupied homes. First births bracket the periodic village
pass, suppression with existing cats tests its cap. A restart of the wait on return distinguishes
local from level timing. A blank window alone cannot establish a prohibition.
"""
from probekit import field, journeys


def prepare(context):
    field.prepare(context, ("Pos", "variant", "Age", "PersistenceRequired"),
                  selectors=("@e[type=cat,tag=!counted]",), extra=("tag @s add counted",))


def run(context):
    s = context.server
    alice = s.join("alice")
    s.setup("tick rate 1000", "gamemode creative alice", "difficulty peaceful", "time set 14000")

    def hall(beds, cats, distance):
        s.rules(mob_spawning=False)
        field.clear(s)
        place = f"{distance}.5 -60 0.5"
        s.setup(f"tp alice {place}", "?fill -12 -60 -12 12 -55 12 air")
        commands = []
        for i in range(beds):
            x = 2 * (i % 6) - 5
            z = 4 * (i // 6) - 2
            commands += [f"setblock {x} -60 {z+1} red_bed[part=foot,facing=north]",
                         f"?setblock {x} -60 {z} red_bed[part=head,facing=north]",
                         f"summon villager {x+.5} -60 {z+2.5} {{PersistenceRequired:1b}}"]
        s.setup(*commands)
        s.step(600)
        result = []
        for returned in (False, True):
            if returned:
                journeys.unload(context, [(alice, place)])
                s.step(200)
            homes = [field.passed(s, f"block {2*(i%6)-5} -60 {4*(i//6)-2} red_bed[occupied=true]") for i in range(beds)]
            windows = []
            for _ in range(8):
                s.setup("?kill @e[type=cat]")
                s.step(21)
                if cats:
                    s.setup(*(f'summon cat {i} -60 8 {{Tags:["existing"],NoAI:1b,PersistenceRequired:1b}}' for i in range(cats)))
                s.rules(mob_spawning=True)
                windows.append(field.measure(context, 2400))
                s.rules(mob_spawning=False)
            result.append({"occupied": homes, "windows": windows})
        return result

    for beds, cats, distance in ((4, 0, 0), (5, 0, 0), (6, 0, 0), (10, 0, 0), (10, 4, 0), (10, 5, 0),
                                 (10, 0, 16), (10, 0, 32), (10, 0, 64)):
        context.case(f"{beds} beds {cats} cats player {distance} away", lambda: hall(beds, cats, distance))
