# SPDX-License-Identifier: AGPL-3.0-only
"""Age and ForcedAge before and just after the click distinguish whole-second
rounding from fractional growth. Compare the first adult tick with the unfed
control. Equal heal intervals above and below cover point to altitude, a
difference to precipitation. Eight copies of every feeding and four of each
height/weather pair, seed 1729. Two are inert and two have AI, returned
to their original position before each tick. Silence is a bounded sample.
"""
from probekit.scene import HEARD, body, data, packets
from probekit.stage import Stage

HEIGHTS = (187, 188, 189, 192, 195, 196, 197)
LOG = "growth:log"


def prepare(context):
    context.server.pack("growth", {
        "function_tag:minecraft/tick.json": {"values": ["growth:tick"]},
        "function:growth/tick.mcfunction": "\n".join([
            "scoreboard players add #t growth 1",
            *(f"execute as @e[tag=h{height}_{j}] run tp @s {i*5-1.5} {height} {j*5-4.5}"
              for i, height in enumerate(HEIGHTS) for j in (1, 3, 5, 7)),
            "execute as @e[tag=patient] run function growth:health",
            "execute as @e[tag=baby] run function growth:age"]) + "\n",
        "function:growth/health.mcfunction": "\n".join([
            "execute store result score #now growth run data get entity @s Health 1000",
            "execute unless score #now growth = @s growth run function growth:change",
            "scoreboard players operation @s growth = #now growth"]) + "\n",
        "function:growth/change.mcfunction": "\n".join([
            f"data modify storage {LOG} heals append value {{}}",
            f"execute store result storage {LOG} heals[-1].t int 1 run scoreboard players get #t growth",
            *(f"data modify storage {LOG} heals[-1].{key} set from entity @s {key}" for key in ("Health", "Tags", "Pos"))]) + "\n",
        "function:growth/age.mcfunction": "\n".join([
            f"data modify storage {LOG} ages append value {{}}",
            *(f"data modify storage {LOG} ages[-1].{key} set from entity @s {key}" for key in ("Age", "ForcedAge"))]) + "\n"})


def run(context):
    s = context.server
    s.setup("tick rate 200", "scoreboard objectives add growth dummy")
    stage = Stage(context, "alice")
    alice = stage.players["alice"]

    def feed(age, snowball):
        stage.clear((0, 0))
        who = stage.summon("happy_ghast", .5, -60, 2.5, "Age:-24000,NoGravity:1b")
        stage.hold("alice", "snowball 2" if snowball else "air")
        s.step(2)
        target = stage.id(who)
        s.setup(f"data merge entity {who} {{Age:{age},ForcedAge:0,Tags:[baby]}}", f"?data remove storage {LOG} ages")
        before = body(s, who, "Age ForcedAge")
        alice.send("use_entity", target=target, mouse=0, hand=0, sneaking=False)
        reply = alice.rows()
        after = body(s, who, "Age ForcedAge")
        held = stage.held("alice")
        s.step(220)
        s.setup(f"tag {who} remove baby")
        # Avoid cutting a long reply. Each command asks for one tick.
        rows = s.answers([f"data get storage {LOG} ages[{i}]" for i in range(220)], asking=True)
        return {"before": before, "click": after, "held": held, "ticks": [data(row) for row in rows],
                "heard": packets(context, reply + alice.rows(), HEARD)}

    for age in (-24000, -199, -1):
        for fed in (True, False):
            context.case(f"age {age} with {'snowball' if fed else 'hand'}", lambda: [feed(age, fed) for _ in range(8)])

    def heal(weather):
        s.setup("?kill @e[type=happy_ghast]", "gamemode spectator alice", "tp alice 12.5 193 10.5",
                f"weather {weather}", "?fill -4 204 -4 30 204 30 air", "fill -4 204 13 30 204 30 stone")
        s.step(200)
        s.setup("scoreboard players set #t growth 0", f"?data remove storage {LOG} heals")
        alice.rows()
        for i, height in enumerate(HEIGHTS):
            for j in range(8):
                s.setup(f'summon happy_ghast {i*5-1.5} {height} {j*5-4.5} '
                        f'{{Tags:["patient","h{height}_{j}"],Health:5f,NoGravity:1b,NoAI:{1 - j % 2}b}}')
        s.step(1220)
        rows = alice.rows()
        # Count by index in batches. A missing first row would hide a broken pack.
        first = data(s.ask(f"data get storage {LOG} heals[0]"))
        changes = [first]
        for start in range(1, 1000, 60):
            batch = s.answers([f"data get storage {LOG} heals[{i}]" for i in range(start, start + 60)], asking=True)
            found = [data(row, optional=True) for row in batch]
            changes.extend(row for row in found if row is not None)
            if None in found:
                break
        return {"changes": changes, "sounds": packets(context, rows, HEARD)}

    for weather in ("clear", "rain"):
        context.case(weather, lambda: heal(weather))
