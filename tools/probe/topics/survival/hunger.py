# SPDX-License-Identifier: AGPL-3.0-only
"""One run per difficulty, rule and starting point. All of it is deterministic.

A tick function logs Alice's health and food before every turn while the world runs. Rows
keep only the turns on which something other than the timer changed, and the first and last.
"feeding" cases start from the named food level with empty saturation. Starvation shows
where each difficulty stops. The "effort" cases run with a stopped world and give the
exhaustion and food after a movement of the client, so equal steps can be compared.
"""
from probekit import ProbeError
from probekit.survival import Trial, action, move, respawn, value

VITALS = ("Health", "foodLevel", "foodSaturationLevel", "foodExhaustionLevel", "foodTickTimer")


def prepare(context):
    fields = [f"data modify storage meal:log r[-1].{key} set from entity @s {key}" for key in VITALS]
    context.server.pack("meal", {
        "function_tag:minecraft/tick.json": {"values": ["meal:gate"]},
        "function:meal/gate.mcfunction":
            "execute if score #left record matches 1.. as @a[name=alice] run function meal:read\n",
        "function:meal/read.mcfunction": "\n".join([
            "scoreboard players remove #left record 1", "data modify storage meal:log r append value {}", *fields]) + "\n"})


def run(context):
    server = context.server
    trial = Trial(context, "alice", rate=100)
    alice = trial.players["alice"]
    server.setup("scoreboard objectives add record dummy", "scoreboard players set #left record 0")

    def drained(food):
        """Full health, the given food and no saturation or exhaustion to speak of."""
        server.setup("?difficulty normal", "gamerule naturalRegeneration false", "tp alice 0.5 -60 0.5", "?clear alice",
                     "?effect clear alice", "effect give alice instant_health 1 9", "effect give alice saturation 1 9")
        server.step(25)
        server.setup("effect give alice hunger 600 100 true")
        for _ in range(4000):
            now = trial.data("alice", ("foodLevel", "foodSaturationLevel", "foodExhaustionLevel"))
            if now["foodLevel"] <= food and now["foodSaturationLevel"] == 0:
                break
        else:
            raise ProbeError("hunger never reached the level")
        server.setup("?effect clear alice")
        return now

    def log(turns, difficulty, natural, setup=()):
        server.setup("?data remove storage meal:log r", f"?difficulty {difficulty}",
                     f"gamerule naturalRegeneration {str(natural).lower()}", *setup,
                     f"scoreboard players set #left record {turns}", "tick unfreeze")
        try:
            for _ in range(600):
                if not server.ask("scoreboard players get #left record")[0].split(" has ")[1].startswith("0 "):
                    continue
                break
        finally:
            server.freeze()
        rows, last = [], None
        for at, lines in enumerate(server.answers([f"data get storage meal:log r[{i}]" for i in range(turns)], asking=True)):
            row = [value(lines).get(key) for key in VITALS]
            if last is None or row[:4] != last[:4] or row[4] < last[4] or at == turns - 1:
                rows.append([at, *row])
            last = row
        if trial.data("alice", ("Health",))["Health"] <= 0:
            respawn(alice)
        return rows

    def feeding(food, harm, difficulty, natural=True, turns=200, setup=()):
        start = drained(food) if food < 20 else None
        if food == 20:
            drained(19)
            server.setup("?difficulty peaceful", "gamerule naturalRegeneration true")
            for _ in range(400):
                if trial.data("alice", ("foodLevel",))["foodLevel"] == 20:
                    break
        if harm:
            server.setup(f"damage alice {harm} generic")
        return {"start": start, "turns": log(turns, difficulty, natural, setup)}

    for food, harm in ((20, 0), (20, 8), (19, 8), (18, 8), (17, 8), (7, 8)):
        context.case(f"food {food} after {harm} damage on normal", lambda: feeding(food, harm, "normal"))
    for difficulty in ("peaceful", "easy", "normal", "hard"):
        for harm in (7, 11, 18):
            context.case(f"food 0 after {harm} damage on {difficulty}", lambda: feeding(0, harm, difficulty, turns=260))
        context.case(f"food 0 without the rule on {difficulty}", lambda: feeding(0, 7, difficulty, False))
    for food, harm in ((20, 0), (20, 8), (15, 0), (15, 8)):
        for natural in (True, False):
            context.case(f"food {food} after {harm} damage on peaceful, rule {natural}",
                         lambda: feeding(food, harm, "peaceful", natural))
    for amplifier in (0, 1, 4):
        context.case(f"hunger {amplifier}", lambda: feeding(12, 0, "normal", setup=(
            f"effect give alice hunger 8 {amplifier}",)))
        context.case(f"saturation {amplifier}", lambda: feeding(12, 0, "normal", turns=10, setup=(
            f"effect give alice saturation 1 {amplifier}",)))
    context.case("hunger on peaceful", lambda: feeding(12, 0, "peaceful", setup=("effect give alice hunger 8 4",)))

    def effort(packets, before=(), setup=(), each=1):
        server.setup("?difficulty normal", "gamerule naturalRegeneration false", "fill -2 -60 -2 14 -56 2 air",
                     "tp alice 0.5 -60 0.5 270 0", "?effect clear alice",
                     "effect give alice saturation 1 9", *setup)
        server.step(3)
        alice.batch(move(.5, -60, .5, True))
        if before:
            alice.batch(*before)
        server.step(2)
        rows = [trial.data("alice", ("foodExhaustionLevel", "foodSaturationLevel", "Pos"))]
        for first in range(0, len(packets), each):
            alice.batch(*packets[first:first + each])
            server.step(1)
            rows.append(trial.data("alice", ("foodExhaustionLevel", "foodSaturationLevel", "Pos")))
        alice.batch(action(alice, sprint_ends))
        return [[r["foodExhaustionLevel"], r["foodSaturationLevel"], r["Pos"][0], r["Pos"][1]] for r in rows]

    command = context.version.form("sneaking") == "entity_action"
    sprint, sprint_ends = (3, 4) if command else (1, 2)
    run_on = [action(alice, sprint)]
    walk = [move(.5 + .25 * i, -60, .5, True) for i in range(1, 21)]
    hop = [move(.7, -59.58, .5), move(.9, -59.25, .5), move(1.1, -59, .5), move(1.3, -59.2, .5), move(1.5, -60, .5, True)]
    context.case("effort walking", lambda: effort(walk, each=4))
    context.case("effort sprinting", lambda: effort(walk, run_on, each=4))
    context.case("effort jumping", lambda: effort(hop))
    context.case("effort sprint jumping", lambda: effort(hop, run_on))
    context.case("effort swimming", lambda: effort(walk, setup=("fill 0 -60 0 8 -58 0 water",), each=4))
    context.case("effort swimming fast", lambda: effort(walk, run_on, setup=("fill 0 -60 0 8 -58 0 water",), each=4))
    context.case("effort wading", lambda: effort(walk, setup=("fill 0 -60 0 8 -60 0 water",), each=4))
    context.case("effort climbing", lambda: effort(
        [move(.5, -60 + .11 * i, .5, False) for i in range(1, 21)],
        setup=("fill 1 -60 0 1 -56 0 stone", "fill 0 -60 0 0 -56 0 ladder[facing=west]"), each=4))

    def breaking(tool, block):
        server.setup("?gamemode survival alice", f"item replace entity alice weapon.mainhand with {tool}", f"setblock 2 -60 0 {block}")
        place = {"location": {"x": 2, "y": -60, "z": 0}, "face": 1, "sequence": 1}
        return effort([["block_dig", {"status": 0, **place}]], setup=(f"setblock 2 -60 0 {block}",))

    context.case("effort breaking", lambda: [breaking(tool, block) for tool, block in
                                             (("stick", "short_grass"), ("iron_shovel", "sand"), ("stick", "torch"))])
