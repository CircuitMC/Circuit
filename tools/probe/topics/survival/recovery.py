# SPDX-License-Identifier: AGPL-3.0-only
"""One landing per difficulty, food and regeneration setting on the seed in the definition.

Find the first ground report after Levitation. Compare every change in health with the
food timer rollover, exhaustion, saturation and food. Healing with a stationary timer
or food rising independently in Peaceful needs a separate clock. Changes with the
rule off identify which clock ignores it. The client supplies the rise and fall.
"""
from probekit import ProbeError
from probekit.survival import Trial, move, value

VITALS = ("Health", "foodLevel", "foodSaturationLevel", "foodExhaustionLevel", "foodTickTimer")
FIELDS = (*VITALS, "Pos", "OnGround", "active_effects")


def prepare(context):
    # One row per world turn, even when the console misses a turn. Keep the first 101
    # samples starting with the first landing. The clock is live throughout the fall.
    fields = [f"data modify storage landing:log r[-1].{key} set from entity @s {key}" for key in VITALS]
    context.server.pack("landing", {
        "function_tag:minecraft/tick.json": {"values": ["landing:gate"]},
        "function:landing/gate.mcfunction":
            "execute if score #left record matches 1.. as @a[name=alice,nbt={OnGround:1b}] run function landing:read\n",
        "function:landing/read.mcfunction": "\n".join([
            "scoreboard players remove #left record 1",
            "data modify storage landing:log r append value {}",
            "execute store result storage landing:log r[-1].turn int 1 run scoreboard players get @s turns",
            *fields]) + "\n"})


def run(context):
    server = context.server
    trial = Trial(context, "alice", "watch", rate=20)
    alice = trial.players["alice"]
    server.setup("scoreboard objectives add record dummy")
    count = context.data["defaults"]["ticks"] + 1

    def land(difficulty, empty, natural):
        server.setup("?difficulty normal", "gamerule naturalRegeneration false", "tp alice 0.5 -60 0.5",
                     "?effect clear alice", "effect give alice instant_health 1 9", "effect give alice saturation 1 9")
        server.step(25)
        if empty:
            server.setup("effect give alice hunger 60 255 true")
            for _ in range(20):
                server.step(20)
                if trial.data("alice", ("foodLevel",))["foodLevel"] == 0:
                    break
            else:
                raise ProbeError("hunger never exhausted the food")
        server.setup("?effect clear alice", "damage alice 10 generic", "effect give alice levitation 1 1 true")
        alice.rows()
        alice.batch(move(.5, -57, .5))
        server.step(21)
        before = trial.data("alice", FIELDS, ("active_effects",))
        if before["OnGround"] or before["active_effects"] or before["Health"] >= 20:
            raise ProbeError(f"expected a wounded airborne player after levitation: {before}")
        server.setup("?data remove storage landing:log r", f"?difficulty {difficulty}",
                     f"gamerule naturalRegeneration {str(natural).lower()}", f"scoreboard players set #left record {count}",
                     "tick unfreeze")
        try:
            alice.batch(move(.5, -58, .5), move(.5, -59, .5), move(.5, -60, .5, True))
            trial.turns(count + 4)
        finally:
            server.freeze()
        rows = [value(lines) for lines in server.answers([f"data get storage landing:log r[{i}]" for i in range(count)], asking=True)]
        start = rows[0]["turn"]
        for index, row in enumerate(rows):
            if not set(VITALS) <= row.keys() or row["turn"] - start != index:
                raise ProbeError(f"missing landing sample {index}: {row}")
            row["turn"] -= start
        return {"before": before, "landing and next turns": rows, "events": trial.events()}

    for level, starved in (("normal", False), ("peaceful", True)):
        for rule in (True, False):
            context.case(f"{level} natural regeneration {rule}", lambda: land(level, starved, rule))
