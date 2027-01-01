# SPDX-License-Identifier: AGPL-3.0-only
"""Villagers alone in halls of stone with a bed, a bell and a workstation, followed through days.

A row of a log is written when something changes: the place a villager is at, what it remembers, whether it sleeps.
Places are the bed, the station and the bell if the villager is within two and a half blocks, else "about".
"""
import math

from probekit import snbt
from probekit.stage import FLOOR, Stage


def run(context):
    server = context.server
    stage = Stage(context, "alice")
    stage.setup("tick rate 100")
    cycle = context.version.name("rule", "daylight_cycle")

    def hall(x, wide=12, deep=9):
        """An empty hall whose floor begins at x, 0."""
        stage.setup(f"fill {x - 1} {FLOOR - 1} -1 {x + wide} {FLOOR + 3} {deep} stone", f"fill {x} {FLOOR} 0 {x + wide - 1} {FLOOR + 2} {deep - 1} air")

    def bed(x, z):
        return [f"setblock {x} {FLOOR} {z + 1} red_bed[facing=north,part=foot]", f"setblock {x} {FLOOR} {z} red_bed[facing=north,part=head]"]

    def reset(*halls, wide=12, time=2000, day=False):
        stage.setup(f"gamerule {cycle} false", "?kill @e[type=!player]", f"tp alice 100.5 {FLOOR} -30.5")
        for x in range(0, 192, 32):
            stage.setup(f"?fill {x - 1} {FLOOR} -1 {x + 30} {FLOOR + 3} 20 air")
        for x in halls:
            hall(x, wide)
        server.step(2)
        stage.setup("?kill @e[type=!player]", f"time set {time}")
        if day:
            stage.setup(f"gamerule {cycle} true")

    def villager(x, z, profession="none", extra="", xp=0):
        return stage.summon("villager", x + .5, FLOOR, z + .5, f'Silent:1b,Xp:{xp},{extra}VillagerData:{{profession:"minecraft:{profession}",level:1,type:"minecraft:plains"}}')

    def look(handles):
        paths = ("Pos", "Brain.memories", "VillagerData.profession", "SleepingX", "sleeping_pos")
        rows = server.answers([f"data get entity {one} {path}" for one in handles for path in paths])
        seen = []
        for start in range(0, len(rows), len(paths)):
            pos, memories, profession, x, bed_pos = (snbt.answer(row) for row in rows[start:start + len(paths)])
            seen.append({"at": pos, "remembers": sorted(key.removeprefix("minecraft:") for key in memories or {}), "memories": memories or {},
                         "profession": (profession or "").removeprefix("minecraft:"), "asleep": x is not None or bed_pos is not None})
        return seen

    def follow(handles, places, ticks, every=20):
        begin, logs, last = server.game_time(), [[] for _ in handles], [None] * len(handles)
        for passed in range(0, ticks, every):
            server.step(every)
            for number, now in enumerate(look(handles)):
                near = [name for name, spot in places[number].items() if math.dist((now["at"][0], now["at"][2]), (spot[0] + .5, spot[1] + .5)) <= 2.5]
                row = [near[0] if near else "about", now["profession"], "asleep" if now["asleep"] else "awake",
                       [one for one in now["remembers"] if one in ("home", "job_site", "potential_job_site", "meeting_point")]]
                if row != last[number]:
                    logs[number].append([server.game_time() - begin, *row])
                    last[number] = row
        return logs

    # One day from dawn to dawn.
    who = {"farmer": ("farmer", "", 20), "unemployed": ("none", "", 0), "nitwit": ("nitwit", "", 0), "child": ("none", "Age:-60000,", 0),
           "farmer without a bed": ("farmer", "", 20), "farmer without a bell": ("farmer", "", 20)}

    def day(start):
        reset(*(32 * n for n in range(len(who))), time=start, day=True)
        handles, places = [], []
        for number, (name, (profession, extra, xp)) in enumerate(who.items()):
            x = 32 * number
            spots = {"bed": (x + 1, 1), "bell": (x + 10, 1), "station": (x + 6, 7)}
            if "without a bed" not in name:
                stage.setup(*bed(x + 1, 1))
            if "without a bell" not in name:
                stage.setup(f"setblock {x + 10} {FLOOR} 1 bell[attachment=floor]")
            if profession != "none" or name == "child":
                stage.setup(f"setblock {x + 6} {FLOOR} 7 composter")
            handles.append(villager(x + 5, 4, profession, extra, xp))
            places.append(spots)
        logs = follow(handles, places, 24000)
        stage.setup(f"gamerule {cycle} false")
        return dict(zip(who, logs))
    for number in (1, 2):
        context.case(f"a day from 0, run {number}", lambda: day(0))

    def dawn():
        reset(0, time=23980)
        stage.setup(*bed(1, 1))
        one = villager(2, 1)
        server.step(400)
        stage.setup(f"gamerule {cycle} true")
        log = follow([one], [{"bed": (1, 1)}], 80, 1)[0]
        stage.setup(f"gamerule {cycle} false")
        return log
    context.case("a villager at its bed from 20 ticks before dawn", dawn)

    # The bed and the bell break just before the hours change; what does the villager remember?
    def broken(what, at):
        reset(0, time=at, day=True)
        stage.setup(*bed(1, 1), f"setblock 10 {FLOOR} 1 bell[attachment=floor]", f"setblock 6 {FLOOR} 7 composter")
        one = villager(5, 4, "farmer", xp=20)
        spots = {"bed": (1, 1), "bell": (10, 1), "station": (6, 7)}
        server.step(400)
        before = look([one])[0]["remembers"]
        stage.setup(*([f"fill 1 {FLOOR} 1 1 {FLOOR} 2 air"] if what == "bed" else [f"setblock 10 {FLOOR} 1 air"] if what == "bell" else [f"setblock 6 {FLOOR} 7 air"]))
        log = follow([one], [spots], 2400, 5)[0]
        stage.setup(f"gamerule {cycle} false")
        return {"before": before, "after": log}
    for what in ("bed", "bell", "station"):
        for at in (1500, 8500, 11500, 14000):
            context.case(f"the {what} breaks at {at + 400}", lambda: broken(what, at))

    # Jobs that cannot be reached, and the hours in between.
    def search(blocked, opened, wide=14):
        """`blocked` looms stand behind a wall, nearest first; the nearest is freed after `opened` ticks."""
        reset(0, wide=wide, time=2500)
        begin = server.game_time()
        spots = [(5 + n, 8) for n in range(blocked)]
        stage.setup(f"fill -1 {FLOOR} 7 {wide} {FLOOR + 2} 7 stone")
        one = villager(5, 1)
        stage.setup(*(f"setblock {x} {FLOOR} {z} loom" for x, z in spots))
        if opened is not None:
            if opened:
                server.step(opened)
            stage.setup(f"fill 5 {FLOOR} 7 5 {FLOOR + 1} 7 air")
        claimed = None
        for _ in range(240):
            server.step(5)
            now = look([one])[0]
            if now["profession"] == "shepherd":
                claimed = [server.game_time() - begin, now["memories"]["minecraft:job_site"]["value"]["pos"]]
                break
        return {"claimed": claimed}
    context.case("one job behind a wall that stays closed", lambda: search(1, None))
    for blocked in (1, 2, 4, 5, 6):
        for opened in (0, 60, 200, 400):
            context.case(f"{blocked} jobs behind a wall, the nearest free after {opened}", lambda: search(blocked, opened))

    def equal(first, second):
        """Two jobs equally far away: which one, and how soon?"""
        found = []
        for _ in range(4):
            reset(0, wide=13, time=2500)
            one = villager(6, 4)
            begin = server.game_time()
            for x, z in (first, second):
                stage.setup(f"setblock {x} {FLOOR} {z} loom")
            for _ in range(80):
                server.step(5)
                now = look([one])[0]
                if now["profession"] == "shepherd":
                    found.append([server.game_time() - begin, now["memories"]["minecraft:job_site"]["value"]["pos"]])
                    break
            else:
                found.append(None)
        return found
    for first, second in (((3, 4), (9, 4)), ((9, 4), (3, 4)), ((6, 1), (6, 7)), ((6, 7), (6, 1)), ((3, 4), (6, 1)), ((9, 4), (6, 7))):
        context.case(f"jobs at {first} and {second}", lambda: equal(first, second))

    # A bell rung by hand.
    def ring(distance, bed_state="free", claimed=True, wall=False, time=3000):
        wide = distance + 6
        reset(time=time)
        stage.setup(f"fill -1 {FLOOR - 1} -1 {wide} {FLOOR + 3} 9 stone", f"fill 0 {FLOOR} 0 {wide - 1} {FLOOR + 2} 8 air")
        spots = {"bed": (3, 7), "bell": (distance + 3, 4), "station": (3, 1)}
        if bed_state != "missing":
            stage.setup(*bed(3, 7 - 1))
        stage.setup(f"setblock 3 {FLOOR} 1 composter")
        if claimed:
            stage.setup(f"setblock {distance + 3} {FLOOR} 4 bell[attachment=floor]")
        one = villager(3, 4, "farmer", xp=20)
        server.step(300)
        if not claimed:
            stage.setup(f"setblock {distance + 3} {FLOOR} 4 bell[attachment=floor]")
        if wall:
            stage.setup(f"fill {distance + 1} {FLOOR} 0 {distance + 1} {FLOOR + 2} 8 stone")
        if bed_state == "blocked":
            stage.setup(f"fill 2 {FLOOR} 5 4 {FLOOR + 2} 8 stone replace air")
        stage.setup(f"tp {one} 3.5 {FLOOR} 4.5", f"tp alice {distance + 3.5} {FLOOR} 6.5 180 0")
        server.step(1)
        before = look([one])[0]
        stage.players["alice"].use_on(distance + 3, FLOOR, 4, face=3)
        steps, last, log = [], before["at"], []
        for number in range(60):
            server.step(10)
            now = look([one])[0]
            steps.append(round(math.dist(now["at"], last) / 10, 3))
            last = now["at"]
            near = [name for name, spot in spots.items() if math.dist((now["at"][0], now["at"][2]), (spot[0] + .5, spot[1] + .5)) <= 2.5]
            if not log or log[-1][1] != near:
                log.append([number * 10 + 10, near])
        return {"remembers": before["remembers"], "places": log, "speed": steps}
    for distance in (8, 30, 31, 32, 33, 34, 46, 48, 50):
        context.case(f"a bell {distance} blocks away", lambda: ring(distance))
    for state in ("blocked", "missing"):
        context.case(f"a bell, the bed {state}", lambda: ring(8, state))
    context.case("a bell nobody has met at", lambda: ring(8, claimed=False))
    context.case("a bell behind a wall", lambda: ring(8, wall=True))
    context.case("a bell at the hour of rest", lambda: ring(8, time=13000))
