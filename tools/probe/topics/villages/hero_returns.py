# SPDX-License-Identifier: AGPL-3.0-only
"""Measure the next item from the moment of return. About 325 rather than 625 ticks after
a 300 tick head start suggests a retained wait. Compare the distribution after a delivered
gift with both the fresh timer and the longer repeat timer. A broken attempt at distance
may restart before approach. Seed 439, twelve trials per interruption. Verify both the
column test and disappearance of the UUID, and record the first and last game times.
"""
from probekit import ProbeError
from probekit.merchants import resident
from probekit.scenes import Scene, entity, hall, history, journal, unload


def prepare(context):
    journal(context, {"item": ("@e[type=item,limit=1]", "Item Thrower UUID")})


def run(context):
    server = context.server
    stage = Scene(context, "alice", "bob")
    stage.setup("time set 2500")

    def wait(limit):
        begin = server.game_time()
        for _ in range(limit // 200):
            for row in history(server, 200):
                if row["item"]:
                    return [row["game"] - begin, row["item"]]
        return None

    def gift(action):
        # Match hero_breaks, including the narrow unfenced hall for column returns.
        stage.clear((.5, 2.5), (40.5, 40.5), radius=30)
        x = 12 if action == "approach" else 2
        hall(server, width=x+3 if x == 12 else 3, depth=5)
        stage.setup("tp alice 0.5 -60 2.5 -90 0")
        if x == 12:
            stage.setup(f"fill {x-1} -60 1 {x+1} -60 3 oak_fence", f"setblock {x} -60 2 air")
        who = stage.summon("villager", x+.5, -60, 2.5, "Xp:20," + resident("none", level=2))
        server.step(5)
        stage.setup("effect give alice hero_of_the_village infinite 0 true")
        result = {"begin": server.game_time(), "villager": entity(server, who, "UUID Pos VillagerData Xp")}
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
            stage.setup("tp bob 40.5 -60 40.5")
        stage.setup(f"tp alice {x-2.5 if x == 12 else .5} -60 2.5 -90 0")
        server.step()
        stage.players["alice"].look(-90, 0)
        result["back"] = server.game_time()
        result["returned"] = entity(server, who, "UUID Pos VillagerData Xp")
        result["next"] = wait(7000)
        return result

    for action in ("300 ticks", "after gift", "approach"):
        for i in range(12):
            context.case(f"{action} trial {i}", lambda: gift(action))
