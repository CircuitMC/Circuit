# SPDX-License-Identifier: AGPL-3.0-only
"""The open gap is two blocks tall. A potential job before the next claim distinguishes
planning from acquiring a profession. Compare the first successful search with and without
removing the nearest obstruction and after reversing insertion order. If the second villager
claims a known occupied loom during absence, inspect which villager keeps it on return.
Seed 401, eight trials per opening time, tie order and contested reservation.
"""
from probekit import ProbeError
from probekit.merchants import resident
from probekit.scenes import Scene, check, entity, hall, history, journal

KEYS = "Brain VillagerData"


def prepare(context):
    journal(context, {name: (f"@e[tag={name},limit=1]", KEYS) for name in ("worker", "other")})


def run(context):
    server = context.server
    stage = Scene(context, "alice")
    stage.setup("time set 2500", "gamemode spectator alice", "tp alice 5.5 -60 3.5")

    def worker(tag="worker"):
        return stage.summon("villager", 6.5, -60, 4.5, f'Tags:["{tag}"],' + resident("none"))

    def reset():
        stage.setup("?kill @e[type=!player]")
        server.step(21)
        hall(server, width=14)
        server.step(2)

    def search(delay):
        reset()
        stage.setup("fill 0 -60 7 13 -58 7 stone", "fill 6 -60 8 11 -60 8 loom")
        worker()
        rows = history(server, delay) if delay else []
        if delay is not None:
            stage.setup("fill 6 -60 7 6 -59 7 air")
        return {"before": rows, "after": history(server, 1000)}

    def tied(pair):
        reset()
        worker()
        for x, z in pair:
            stage.setup(f"setblock {x} -60 {z} loom")
        return history(server, 500)

    def contested():
        reset()
        stage.setup("setblock 7 -60 4 loom")
        who = worker()
        result = {"first": history(server, 500)}
        before = entity(server, who, "Brain Pos")
        if not before or "minecraft:job_site" not in before.get("Brain", {}).get("memories", {}):
            raise ProbeError("no initial reservation")
        server.load(320, 0, 335, 15)
        stage.setup(f"tp {who} 322.5 -60 4.5", "forceload remove 320 0")
        result["leaving"] = []
        try:
            for _ in range(100):
                result["leaving"].extend(history(server, 5))
                if not check(server, "loaded 322 -60 4") and not check(server, "entity " + who):
                    break
            else:
                raise ProbeError("worker did not unload")
            result["absent"] = server.game_time()
            worker("other")
            result["second"] = history(server, 500)
        finally:
            server.load(320, 0, 335, 15)
        server.step(4)
        result["returned"] = entity(server, who, "Brain Pos")
        stage.setup(f"tp {who} 8.5 -60 4.5", "forceload remove 320 0")
        result["both"] = history(server, 500)
        return result

    for i in range(8):
        for delay in (0, 60, 200, 400, None):
            context.case(f"six looms opening {delay} trial {i}", lambda: search(delay))
        for pair in (((3, 4), (9, 4)), ((6, 1), (6, 7))):
            for order in (pair, pair[::-1]):
                context.case(f"placed {order} trial {i}", lambda: tied(order))
        context.case(f"absent worker trial {i}", contested)
