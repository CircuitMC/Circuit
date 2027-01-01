# SPDX-License-Identifier: AGPL-3.0-only
"""One attempt per zombie position, wall and difficulty. Distances are from the pillow.

Compare refusal text, saved spawn and both occupied bits separately. A bound but empty
bed needs a spawn change even on refusal. A wall or depth exception narrows the danger
test. Count a peaceful trial as mob-free if the zombie vanishes before the click.
The second scene tries to retire just the head column, first with the sleeper present,
then after disconnect. Only infer unload behavior if the loaded checks confirm it.
Compare both bits after reload, death and a solo night's skip with the sleeper count.
"""
from probekit.survival import Trial, passed, respawn


def run(context):
    server = context.server
    trial = Trial(context, "alice", "watch", rate=60)
    server.setup("gamerule playersSleepingPercentage 101", "gamerule spawnChunkRadius 0",
                 "fill 9 -61 1 29 -55 14 stone", "fill 9 -56 1 29 -51 14 air")
    place = ("setblock 15 -56 8 red_bed[part=foot,facing=east]", "?setblock 16 -56 8 red_bed[part=head,facing=east]")

    def halves():
        result = []
        for x in (15, 16):
            if not passed(server.ask(f"execute if loaded {x} -56 8")):
                result.append("unloaded")
            elif not passed(server.ask(f"execute if block {x} -56 8 red_bed")):
                result.append("gone")
            else:
                result.append(passed(server.ask(f"execute if block {x} -56 8 red_bed[occupied=true]")))
        return result

    def state():
        keys = ("SleepTimer", "Pos", "SpawnX", "SpawnY", "SpawnZ", "respawn", "SleepingX", "sleeping_pos")
        return {"halves": halves(), "player": trial.data("alice", keys, keys[2:]),
                "day": server.ask("time query daytime"),
                "asleep": server.ask("execute if entity @a[gamemode=!spectator,nbt=!{SleepTimer:0s}]"),
                "events": trial.events()}

    def attempt(level="normal", dx=None, depth=0, wall=False):
        server.setup("time set noon", "?kill @e[type=zombie]", "?fill 15 -56 8 16 -56 8 air",
                     "?fill 17 -56 6 17 -54 10 air", "?fill 18 -61 8 18 -57 8 stone")
        server.step(22)
        server.setup(f"?difficulty {level}", "spawnpoint alice 11 -56 4", "tp alice 14.5 -56 8.5 -90 30",
                     *place, "time set midnight")
        if wall:
            server.setup("fill 17 -56 6 17 -54 10 stone")
        if depth:
            server.setup(f"fill 18 {-56-depth} 8 18 {-55-depth} 8 air")
        if dx is not None:
            server.setup(f"summon zombie {16.5+dx} {-56-depth} 8.5 {{NoAI:1b,PersistenceRequired:1b}}")
        server.step(3)
        there = passed(server.ask("execute if entity @e[type=zombie]"))
        before = state()
        trial.players["alice"].use_on(15, -56, 8)
        trial.players["alice"].request(op="settle")
        server.step(2)
        return {"zombie present": there, "before": before, "after": state()}

    for level in ("normal", "peaceful"):
        context.case(f"{level} alone", lambda: attempt(level))
        for wall in (False, True):
            for dx in (2, 6, 7.9, 8, 8.5, 9, 10):
                context.case(f"{level} east {dx} wall {wall}", lambda: attempt(level, dx, wall=wall))
        for depth in (2, 3, 4, 5):
            context.case(f"{level} underground {depth}", lambda: attempt(level, 2, depth))

    def boundary():
        result = {"enter": attempt()}
        server.setup("tp watch 400.5 -60 400.5", "forceload remove all", "forceload add -16 8")
        trial.players["watch"].look(0, 0)
        server.step(120)
        result["present"] = state()
        trial.players.pop("alice").quit()
        for _ in range(25):
            server.step(20)
            if "unloaded" in halves():
                break
        result["away"] = halves()
        server.load(0, 0, 31, 15)
        server.step(5)
        result["loaded"] = halves()
        trial.players["alice"] = server.join("alice")
        server.setup("tp watch 12.5 -55 6.5")
        server.step(4)
        result["rejoined"] = state()
        result["again"] = attempt()
        server.setup("kill alice")
        server.step()
        result["death"] = {"halves": halves(), "events": trial.events()}
        respawn(trial.players["alice"])
        result["respawn"] = state()
        server.setup("gamerule playersSleepingPercentage 100", "gamerule doDaylightCycle true")
        result["alone"] = attempt()
        server.step(110)
        result["morning"] = state()
        return result

    context.case("bed at the column boundary", boundary)
