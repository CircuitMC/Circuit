# SPDX-License-Identifier: AGPL-3.0-only
"""Repeat cost/side_door/1/7 cow and cost/trapdoor_floor_open/0/11 wolf from navigation.txt.
At x beyond 5 or 9 respectively, crossing z=3.1 distinguishes the detour from going
straight. A turn back, a fall and never approaching the obstacle are different failures.
Compare the first divergent position and motion with Circuit. Seed 367, eight isolated copies
per course, 1500 ticks. Subtract 64 times the copy number from z. Repeated states are omitted.
"""
from probekit.scenes import history, journal

COPIES = range(8)


def prepare(context):
    journal(context, {f"w{i}": (f"@e[tag=w{i},limit=1]", "Pos Motion") for i in COPIES})


def run(context):
    server = context.server
    server.setup("tick rate 1000", "time set midnight")

    def route(cow):
        server.setup("?kill @e[type=!player]")
        server.step(21)
        server.setup("?kill @e[type=!player]")
        end, width = (7, 4) if cow else (11, 3)
        for i in COPIES:
            z = 64*i
            server.setup(f"?fill 0 -1 {z} {end+1} 3 {z+width} stone", f"fill 1 1 {z+2} {end} 3 {z+2} air")
            if cow:
                server.setup(f"fill 2 1 {z+3} 6 3 {z+3} air", f"setblock 4 1 {z+1} oak_door")
            else:
                server.setup(f"setblock 6 0 {z+2} oak_trapdoor[half=top,open=true,facing=north]")
        server.step(4)
        for i in COPIES:
            z = 64*i + 2.5
            data = 'PersistenceRequired:1b,attributes:[{id:"minecraft:max_health",base:1024}],Health:1024f'
            if cow:
                data += ",InLove:60000"
            server.setup(f"summon {'cow' if cow else 'sheep'} {end+.5} 1 {z} {{NoAI:1b,{data}}}",
                         f'summon {"cow" if cow else "wolf"} 1.5 1 {z} {{{data},Tags:["w{i}"]}}')
        return history(server, 1501, batch=80)

    context.case("cost/side_door/1/7 cow", lambda: route(True))
    context.case("cost/trapdoor_floor_open/0/11 wolf", lambda: route(False))
