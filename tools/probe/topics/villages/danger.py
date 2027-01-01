# SPDX-License-Identifier: AGPL-3.0-only
"""Villagers that see something to flee from, the golems they call, and an iron golem that was hit.

A stationary threat stands in the open or behind bars. Log the game time when a golem appears.
`AngerTime` and `AngryAt` say whom it follows.
"""
import math
import time

from probekit import ProbeError, snbt
from probekit.stage import FLOOR, Stage


def run(context):
    server = context.server
    stage = Stage(context, "alice")
    stage.setup("tick rate 100")

    def reset(time=3000, wide=16, deep=16):
        stage.setup("?kill @e[type=!player]", "gamemode creative alice", f"tp alice 100.5 {FLOOR} -30.5")
        server.step(1)
        stage.setup("?kill @e[type=!player]", f"time set {time}", f"fill -1 {FLOOR - 1} -1 {wide} {FLOOR + 6} {deep} stone",
                    f"fill 0 {FLOOR} 0 {wide - 1} {FLOOR + 4} {deep - 1} air", f"fill 0 {FLOOR + 5} 0 {wide - 1} {FLOOR + 6} {deep - 1} glass")

    def villagers(count, slept=None, extra=""):
        now = server.game_time()
        brain = "" if slept is None else f'Brain:{{memories:{{"minecraft:last_slept":{{value:{now - slept}L}}}}}},'
        return [stage.summon("villager", 3.5 + number % 4, FLOOR, 5.5 + number // 4 * 2, f'Silent:1b,{brain}{extra}VillagerData:{{profession:"minecraft:nitwit",level:1,type:"minecraft:plains"}}')
                for number in range(count)]

    def threat(kind="zombie", z=2, bars=False):
        # Shade the zombie without putting anything at eye level in the open trial.
        stage.setup(f"fill 3 {FLOOR + 5} 0 7 {FLOOR + 5} {z} stone")
        if bars:
            stage.setup(f"fill 3 {FLOOR} {z} 7 {FLOOR + 1} {z} iron_bars")
        return stage.summon(kind, 5.5, FLOOR, z - 1.5, "NoAI:1b,Silent:1b,PersistenceRequired:1b")

    places = lambda handles: [snbt.answer(row) for row in server.answers([f"data get entity {one} Pos" for one in handles])]
    memories = lambda handle: sorted(key.removeprefix("minecraft:") for key in snbt.answer(server.ask(f"data get entity {handle} Brain.memories"), {}))

    def panic(kind, seen=60, how="kill", bars=False):
        """The way made every five ticks: under a threat, and after it went."""
        reset()
        one, = villagers(1)
        server.step(40)
        other = threat(kind, bars=bars)
        last, speeds = places([one])[0], []
        def measure(ticks):
            nonlocal last
            for _ in range(ticks // 5):
                server.step(5)
                now = places([one])[0]
                speeds.append(round(math.dist(now, last) / 5, 3))
                last = now
        measure(seen)
        stage.setup(f"kill {other}" if how == "kill" else f"tp {other} 5.5 {FLOOR + 40} .5")
        under = len(speeds)
        measure(300)
        return {"under": speeds[:under], "after": speeds[under:]}
    for number in (1, 2, 3):
        context.case(f"a zombie goes, run {number}", lambda: panic("zombie"))
    context.case("a zombie is taken away", lambda: panic("zombie", how="tp"))
    context.case("a zombie behind bars is taken away", lambda: panic("zombie", how="tp", bars=True))
    context.case("a vindicator goes", lambda: panic("vindicator"))

    def hurt(by):
        """A blow without anything to see."""
        reset()
        one, = villagers(1)
        server.step(40)
        last, speeds = places([one])[0], []
        stage.setup(f"damage {one} 1 {by}")
        for _ in range(60):
            server.step(5)
            now = places([one])[0]
            speeds.append(round(math.dist(now, last) / 5, 3))
            last = now
        return speeds
    for by in ("minecraft:cactus", "minecraft:generic", "minecraft:player_attack by alice"):
        context.case(f"hurt by {by}", lambda: hurt(by))

    def called(count, slept, danger, ticks=1200, time=3000, bars=False):
        reset(time)
        group = villagers(count, slept)
        server.step(5)
        begin = server.game_time()
        if danger:
            threat(bars=bars)
        found, seen = [], 0
        for _ in range(ticks // 10):
            server.step(10)
            now = " ".join(server.ask("execute if entity @e[type=iron_golem]"))
            number = int(now.rsplit("count: ", 1)[1]) if "count: " in now else 0
            if number > seen:
                at = snbt.answer(server.ask("data get entity @e[type=iron_golem,limit=1,sort=nearest] Pos"))
                found.append([server.game_time() - begin, number, [round(value, 2) for value in at] if at else None])
                seen = number
        return {"golems": found, "remember": [memories(one) for one in group][:2]}
    for count in (1, 2, 3, 4, 5):
        context.case(f"{count} rested villagers see a zombie", lambda: called(count, 100, True))
    context.case("3 rested villagers with a zombie behind bars", lambda: called(3, 100, True, bars=True))
    for slept in (None, 23000, 24500, 30000):
        context.case(f"3 villagers that slept {slept} ticks ago see a zombie", lambda: called(3, slept, True))
    for count in (3, 4, 5, 6):
        context.case(f"{count} rested villagers are calm", lambda: called(count, 100, False, ticks=3600, time=10000))

    def forget():
        reset()
        one, = villagers(1)
        guard = stage.summon("iron_golem", 5.5, FLOOR, 5.5, "NoAI:1b")
        server.step(400)
        stage.setup(f"tp {guard} 100.5 {FLOOR} 30.5")
        log, last = [], 0
        for ticks in (0, 1, 2, 20, 100, 200, 300, 400, 500, 550, 599, 600, 601, 620):
            if ticks:
                server.step(ticks - last)
            last = ticks
            brain = snbt.answer(server.ask(f"data get entity {one} Brain.memories"), {})
            log.append([ticks, brain.get("minecraft:golem_detected_recently")])
        return log
    context.case("a villager remembers a golem that left", forget)

    # An iron golem of a village, hit by a player.
    def golem(made_by_player=False):
        reset(wide=40, deep=16)
        one = stage.summon("iron_golem", 5.5, FLOOR, 8.5, f"Silent:1b,PlayerCreated:{int(made_by_player)}b,Health:100f")
        stage.setup("gamemode survival alice", f"tp alice 8.5 {FLOOR} 8.5 90 0", "?effect clear alice", "effect give alice resistance infinite 4 true", "effect give alice saturation infinite 0 true")
        # Her client has to take the columns in before it hears of the golem.
        for _ in range(60):
            server.step(1)
            stage.read()
            if one in stage.ids:
                return one
            time.sleep(.1)
        raise ProbeError("alice never saw the golem")

    def anger(one):
        rows = server.answers([f"data get entity {one} {path}" for path in ("AngerTime", "AngryAt", "Pos")])
        time_, at, pos = (snbt.answer(row) for row in rows)
        return [time_, at is not None, [round(value, 1) for value in pos] if pos else None]

    def provoked(scene, made_by_player=False, ticks=900):
        stage.setup("gamerule forgiveDeadPlayers true", "gamerule universalAnger false")
        one = golem(made_by_player)
        before = anger(one)
        stage.attack("alice", one)
        log = [["hit", anger(one)]]
        server.step(1)
        log.append([1, anger(one)])
        actions = dict(scene)
        done = 1
        for passed in range(20, ticks + 1, 20):
            server.step(passed - done)
            done = passed
            if passed in actions:
                stage.setup(*actions[passed])
                log.append([passed, "then"])
            now = anger(one)
            health = snbt.answer(server.ask("data get entity alice Health"))
            log.append([passed, now, round(health or 0, 1)])
        stage.setup("gamerule forgiveDeadPlayers true", "gamerule universalAnger false")
        return {"before": before, "log": log}
    cell = ["gamemode survival alice", f"fill 20 {FLOOR} 6 24 {FLOOR + 2} 10 stone hollow", f"tp alice 22.5 {FLOOR} 8.5"]
    context.case("a golem hit once", lambda: provoked([]))
    context.case("a golem made by a player hit once", lambda: provoked([], made_by_player=True, ticks=200))
    context.case("a golem loses sight", lambda: provoked([(60, cell), (600, [f"fill 20 {FLOOR} 6 24 {FLOOR + 2} 10 air"])], ticks=1400))
    context.case("a golem's enemy goes far and returns", lambda: provoked([(60, [f"tp alice 100.5 {FLOOR} -30.5"]), (600, [f"tp alice 12.5 {FLOOR} 8.5"])], ticks=1400))
    context.case("a golem's enemy turns creative", lambda: provoked([(60, ["gamemode creative alice"]), (200, ["gamemode survival alice"])], ticks=600))

    def slain(forgive, universal):
        stage.setup("gamerule doImmediateRespawn true", f"gamerule forgiveDeadPlayers {forgive}", f"gamerule universalAnger {universal}")
        one = golem()
        stage.attack("alice", one)
        server.step(40)
        log = [anger(one)]
        stage.setup("kill alice")
        server.step(5)
        server.step(5)
        log.append(anger(one))
        stage.setup("gamemode survival alice", f"tp alice 16.5 {FLOOR} 8.5", "?effect give alice resistance infinite 4 true")
        for _ in range(20):
            server.step(20)
            log.append(anger(one))
        stage.setup("gamerule forgiveDeadPlayers true", "gamerule universalAnger false", "gamerule doImmediateRespawn false")
        return log
    for forgive in ("true", "false"):
        for universal in ("true", "false"):
            context.case(f"its enemy dies, forgive {forgive}, universal {universal}", lambda: slain(forgive, universal))
