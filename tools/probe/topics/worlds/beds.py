# SPDX-License-Identifier: AGPL-3.0-only
"""Compare each refusal with a safe bed at the same time. A moved spawn without occupancy
means binding precedes the danger check. The two sides of the bed and diagonal distinguish
a box around the pillow from a circle or a check at the player. A wall tests line of sight.
An elevated floor lets the zombie float below the bed.
"""
from probekit.views import BODY, BLOCK, CHAT, View, check

KEEP = BLOCK | BODY | CHAT | {"position"}


def run(context):
    server, view = context.server, View(context)
    client = server.join("alice")
    server.setup("tick rate 100", "fill -10 -41 -3 5 -41 3 stone", "gamerule playersSleepingPercentage 101", "tp alice 0.5 -40 0.5")
    server.step(4)

    def state():
        return {"client": view.read(client, KEEP), **check(server, "data get entity alice SpawnX",
                "data get entity alice respawn", "data get entity alice SleepTimer",
                "execute if block 2 -40 0 red_bed[occupied=true]", "execute if block 3 -40 0 red_bed[occupied=true]",
                "execute if entity @e[type=zombie]")}

    def try_bed(x=None, y=0, z=0, wall=False):
        server.setup("?kill @e[type=zombie]", "?fill 2 -40 0 3 -40 0 air", "?fill 5 -40 -2 5 -37 2 air",
                     "time set 18000", "spawnpoint alice -8 -40 0", "tp alice 0.5 -40 0.5",
                     "setblock 2 -40 0 red_bed[part=foot,facing=east]", "?setblock 3 -40 0 red_bed[part=head,facing=east]")
        if wall:
            server.setup("fill 5 -40 -2 5 -37 2 stone")
        if x is not None:
            server.step(22)  # a dying zombie still counts
            server.setup(f"summon zombie {3.5 + x} {-40 + y} {0.5 + z} {{NoAI:1b,NoGravity:1b,PersistenceRequired:1b}}")
        server.step(2)
        view.read(client, KEEP)
        client.use_on(2, -40, 0)
        result = [state()]
        for _ in range(2):
            server.step()
            result.append(state())
        server.setup("setblock 3 -40 0 air")
        server.step(2)
        return [*result, state()]

    context.case("no hostile", try_bed)
    for x in (4, 7.99, 8, 8.01, 8.29, 8.31, 9, 10, -8, -9):
        context.case(f"x {x}", lambda: try_bed(x))
        if x > 0:
            context.case(f"x {x} behind a wall", lambda: try_bed(x, wall=True))
    for y in (-7, -6.5, -6, -5, -4, -2, 2, 4.49, 4.5, 4.51, 5, 6):
        context.case(f"height {y}", lambda: try_bed(3, y))
    context.case("diagonal", lambda: try_bed(7, z=7))
