# SPDX-License-Identifier: AGPL-3.0-only
"""Measure the next item from the moment of return. About 325 rather than 625 ticks after
a 300 tick head start suggests a retained wait. Compare the distribution after a delivered
gift with both the fresh timer and the longer repeat timer. A broken attempt at distance
may restart before approach. Seed 439, twelve trials per interruption. Verify both the
column test and disappearance of the UUID, and record the first and last game times.
"""
from probekit import ProbeError
from probekit.merchants import resident
from probekit.scenes import Scene, hall, history, journal, unload


def prepare(context):
    journal(context, {"item": ("@e[type=item,limit=1]", "Item Thrower UUID")})


def run(context):
    server = context.server
    stage = Scene(context, "alice")
    stage.setup("time set 2500")

    def wait(limit):
        begin = server.game_time()
        for _ in range(limit // 200):
            for row in history(server, 200):
                if row["item"]:
                    return [row["game"] - begin, row["item"]]
        return None

    def gift(action):
        stage.clear((.5, 2.5))
        hall(server, width=15, depth=5)
        x = 12 if action == "approach" else 2
        stage.setup(f"fill {x-1} -60 1 {x+1} -60 3 oak_fence", f"setblock {x} -60 2 air")
        who = stage.summon("villager", x+.5, -60, 2.5, resident("none"))
        server.step(5)
        stage.setup("effect give alice hero_of_the_village infinite 0 true")
        result = {"begin": server.game_time()}
        if action == "approach":
            result["far"] = history(server, 900)
        else:
            if action == "after gift":
                result["first"] = wait(1000)
                if not result["first"]:
                    raise ProbeError("no first gift to interrupt")
                stage.setup("?kill @e[type=item]")
            else:
                server.step(300)
            result["away"] = unload(stage, 0, 0, [who], lambda: server.step(20))
        stage.setup(f"tp alice {x-1.5} -60 2.5 -90 0")
        stage.players["alice"].look(-90, 0)
        result["back"] = server.game_time()
        result["next"] = wait(7000)
        return result

    for action in ("300 ticks", "after gift", "approach"):
        for i in range(12):
            context.case(f"{action} trial {i}", lambda: gift(action))
