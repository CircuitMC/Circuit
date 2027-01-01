# SPDX-License-Identifier: AGPL-3.0-only
"""Three fresh raids for each of Easy, Normal and Hard at both levels (seed 457).
Treat repeated rosters as candidate bases and variations as extras. Compare the last
two groups for a bonus. Check riders against the passenger packets. One raid in each
set has a glass floor except for a stone arc 64 blocks from the middle horn listener.
All three horn listeners are outside the bar. Use actual horizontal distances from the
first spawn block, not the observer name. Spawn elsewhere or no successful spawn leaves
that cutoff open. The west trio straddles 96 blocks from the bed. Check both the boss bar
and the saved centre. On wave one, compare eligible and ineligible witches and a
pillager brought into bell range. Hero on alice alone implies kill credit. A bar disappearing without a reward is not proof of victory.
"""
import math

from probekit import ProbeError
from probekit.raids import MEMBER, PACKETS, TYPES, effects, enter, remaining, saved, village
from probekit.scenes import Scene, check, entities, history, journal, value

OBSERVERS = {"horn63": 127, "horn64": 128, "horn65": 129, "near": -87, "edge": -88, "beyond": -89}


def stone_arc(server):
    # Keep the claim and each observer on a full block. Each fill covers at most 112 x 224 blocks.
    for x in (-104, 8):
        server.setup(f"fill {x} -61 -104 {x+111} -61 119 glass")
    for dz in range(-50, 51):
        x = round(128 - math.sqrt(64**2 - dz**2))
        server.setup(f"fill {x-1} -61 {8+dz} {x+1} -61 {8+dz} stone")


def prepare(context):
    # Capture the first position of each type as well as the count, before another tick of movement.
    journal(context, {kind: (f"@e[type={kind},limit=1]", "Pos UUID Wave RaidId") for kind in TYPES},
            [f"execute store result storage scene:now state.n_{kind} int 1 run execute if entity @e[type={kind}]" for kind in TYPES] +
            ["execute as @e[type=ravager] on passengers run data modify storage scene:now state.riders append from entity @s UUID"])


def run(context):
    server = context.server
    stage = Scene(context, "alice", *OBSERVERS, packets=PACKETS)
    for name, x in OBSERVERS.items():
        stage.setup(f"gamemode creative {name}", f"tp {name} {x} -60 8")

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
        distances = {}
        for kind in TYPES:
            if first.get(kind):
                x, _, z = first[kind]["Pos"]
                distances[kind] = {name: round(math.hypot(math.floor(x)-px, math.floor(z)-pz), 3)
                                   for name, (px, _, pz) in places.items()}
        members = roster()
        return {"ticks": changes, "observers": places, "distances": distances, "members": members, "view": stage.take()}

    def battle(difficulty, level):
        stage.setup("?setblock 14 -60 8 air", "?setblock 13 -60 8 air")
        result = {"home": village(stage, difficulty)}
        result["entry"] = enter(stage, level)
        left = remaining(result["entry"])
        if not left:
            raise ProbeError("no raid omen in the village")
        server.step(left + 5)
        result["start"] = saved(server)
        stage.setup("setblock 13 -60 8 bell[attachment=floor]")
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

    for i in range(3):
        if i == 2:
            stone_arc(server)
        for difficulty in ("easy", "normal", "hard"):
            for level in (1, 5):
                context.case(f"{difficulty} level {level} trial {i} arc {i == 2}", lambda: battle(difficulty, level))
