# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718. One continuous waking period, measured from the real statistic. Bracket 72000,
then give each condition 19200 turns (at least eight nominal check intervals). Early arrivals
falsify the lower bound. Compare later rate by roof, altitude, weather and mode. Check whether a
dimension visit or death clears the statistic and whether the next night tracks the change.
"""
from probekit import field, population, ProbeError


def prepare(context):
    population.prepare(context, ("phantom",), selector="@e[type=phantom,tag=!counted,distance=..128]",
                       extra=("execute store result storage field:tmp r.rest int 1 run scoreboard players get alice rest",))


def run(context):
    s = context.server
    alice = s.join("alice")
    s.setup("tick rate 1000", "time set 1554000", "scoreboard objectives add rest minecraft.custom:minecraft.time_since_rest",
            "spawnpoint alice 0 80 0", "?gamemode survival alice",
            "effect give alice resistance infinite 4 true", "effect give alice saturation infinite 0 true")
    s.rules(immediate_respawn=True)
    categories = context.reports.names("stat_type")
    custom = context.reports.names("custom_stat")
    last = None

    def rest():
        # As in progress/statistics the server can send just the changed counters.
        nonlocal last
        alice.send("client_command", actionId="request_stats")
        for way, packet, data in alice.rows():
            if way == "rx" and packet == "statistics":
                for entry in data["entries"]:
                    if categories[entry["categoryId"]] == "custom" and custom[entry["statisticId"]] == "time_since_rest":
                        last = entry["value"]
        if last is None:
            raise ProbeError("no time since rest statistic")
        return last

    def night(y=80, mode="survival", cover=False, storm=False, ticks=19200):
        s.setup("?kill @e[type=phantom]", "?fill -4 -60 -4 4 128 4 air", f"?setblock 0 {y-1} 0 glass",
                f"?gamemode {mode} alice", f"tp alice 0.5 {y} 0.5", "weather thunder" if storm else "weather clear",
                "time set 1542000" if storm else "time set 1554000")
        if cover:
            s.setup(f"fill -3 {y+3} -3 3 {y+3} 3 stone")
        alice.look(0, 0)
        s.step(120)
        start = rest()
        arrivals = population.census(context, ticks)
        return {"from": start, "to": rest(), **arrivals}

    s.setup("setblock 0 79 0 glass", "tp alice 0.5 80 0.5")
    s.step(5)
    s.step(max(1, 68000 - rest()))
    context.case("threshold", lambda: night(ticks=12000))
    context.case("clear positive control", lambda: night(ticks=48000))
    for y in (-60, 62, 63, 120):
        context.case(f"height {y}", lambda: night(y))
    context.case("roof", lambda: night(cover=True))
    context.case("daytime thunder", lambda: night(storm=True))
    for mode in ("creative", "spectator"):
        context.case(mode, lambda: night(mode=mode))

    def away():
        before = rest()
        s.setup("gamemode creative alice", "execute in minecraft:the_nether run tp alice 0 140 0")
        s.step(120)
        s.setup("execute in minecraft:overworld run tp alice 0 80 0")
        return {"before": before, "return": night()}

    def death():
        before = rest()
        s.setup("kill alice")
        for _ in range(20):
            s.step(10)
            if any(packet == "respawn" for way, packet, _ in alice.rows() if way == "rx"):
                break
        else:
            raise ProbeError("no respawn after death")
        return {"before": before, "respawn": night()}

    alice.request(op="respawn", value=True)
    context.case("after dimension visit", away)
    context.case("after death", death)
