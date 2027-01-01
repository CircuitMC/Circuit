# SPDX-License-Identifier: AGPL-3.0-only
"""Three fresh raids for each of Easy, Normal and Hard at both levels (seed 457).
Treat repeated rosters as candidate bases and variations as extras. Compare the last
two groups for a bonus. Check riders against the separate passenger query.
The centre trio straddles the nominal spawn radius. Use actual distances to each random
spawn, never assume a horn came from the centre or bin by observer name. The outer trio
straddles radius 96. Check both the boss bar and the saved centre. On wave one, compare
eligible and ineligible witches and a pillager brought into bell range. Hero on alice
alone implies kill credit. A bar disappearing without a reward is not proof of victory.
"""
import math

from probekit import ProbeError
from probekit.raids import MEMBER, PACKETS, TYPES, effects, enter, remaining, saved, village
from probekit.scenes import Scene, check, entities, history, journal, value

OBSERVERS = {"west": 7.5, "centre": 8.5, "east": 9.5, "near": 103.5, "edge": 104.5, "beyond": 105.5}


def prepare(context):
    # Capture the first position of each type as well as the count, before another tick of movement.
    journal(context, {kind: (f"@e[type={kind},limit=1]", "Pos UUID Wave RaidId") for kind in TYPES},
            [f"execute store result storage scene:now state.n_{kind} int 1 run execute if entity @e[type={kind}]" for kind in TYPES])


def run(context):
    server = context.server
    stage = Scene(context, "alice", *OBSERVERS, packets=PACKETS)
    for name, x in OBSERVERS.items():
        stage.setup(f"gamemode creative {name}", f"tp {name} {x} -60 8.5")

    def roster():
        return {kind: entities(server, f"@e[type={kind}]", MEMBER) for kind in TYPES}

    def wave():
        # The wait between groups may include a death or membership sweep.
        for _ in range(10):
            if check(server, "entity @e[type=pillager]") or check(server, "entity @e[type=vindicator]"):
                break
            server.step(20)
        changes = history(server, 145)
        first = next((r for r in changes if any(r.get(k) for k in TYPES)), None)
        if first is None:
            return None
        places = {name: value(reply) for name, reply in zip(OBSERVERS, server.answers(
            [f"data get entity {name} Pos" for name in OBSERVERS], asking=True))}
        distances = {k: {name: round(math.dist(first[k]["Pos"], pos), 3)
                         for name, pos in places.items()} for k in TYPES if first.get(k)}
        members = roster()
        riders = server.ask("execute as @e[type=ravager] on passengers run data get entity @s UUID")
        return {"ticks": changes, "observers": places, "distances": distances, "members": members, "riders": riders, "view": stage.take()}

    def battle(difficulty, level):
        result = {"home": village(stage, difficulty)}
        for name, x in OBSERVERS.items():
            stage.setup(f"tp {name} {x} {-59 if x < 10 else -60} 8.5")
        stage.setup("?setblock 14 -60 8 air", "?setblock 13 -60 8 bell[attachment=floor]")
        result["entry"] = enter(stage, level)
        left = remaining(result["entry"])
        if not left:
            raise ProbeError("no raid omen in the village")
        server.step(left + 5)
        result["start"] = saved(server)
        result["waves"] = []
        for index in range(9):
            row = wave()
            if row is None:
                break
            result["waves"].append(row)
            if not index:
                for flag in (0, 1):
                    stage.summon("witch", 16.5+flag, -60, 10.5, f'CanJoinRaid:{flag}b,Tags:["eligible{flag}"]')
                stage.setup("?tp @e[type=pillager,limit=1] 16.5 -60 8.5", "setblock 14 -60 8 redstone_block")
                row["bell"] = history(server, 65)
                row["recruits"] = roster()
                row["heard"] = stage.take()
            stage.setup(*(f"?execute as @e[type={k}] run damage @s 1000 minecraft:player_attack by alice" for k in TYPES))
            server.step(22)
        server.step(100)
        result.update(final=saved(server), rewards=effects(server), views=stage.take(),
                      others=entities(server, "@a[name=!alice]", "Pos active_effects"))
        return result

    for difficulty in ("easy", "normal", "hard"):
        for level in (1, 5):
            for i in range(3):
                context.case(f"{difficulty} level {level} trial {i}", lambda: battle(difficulty, level))
