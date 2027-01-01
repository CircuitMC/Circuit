# SPDX-License-Identifier: AGPL-3.0-only
"""At each difficulty visit a fresh plain on days 3, 63, 64 and 68, eight spawning
windows of 60 ticks per visit, world seed zero. First sight records tick, gear and effects.
Repeated zeros in peaceful are a control. Compare frequencies across days, never a particular
mob roll. This is the low inhabited time arm only. There is no command to set inhabited time.
"""
from probekit.scene import check

MOBS = ("zombie", "zombie_villager", "skeleton", "creeper", "spider", "enderman", "witch", "slime")


def prepare(context):
    fields = ["Pos", "active_effects", "IsBaby", "CanPickUpLoot"]
    fields += ["equipment"] if context.version.can("equipment_field") else ["HandItems", "ArmorItems"]
    log = "data modify storage wild:log rows"
    context.server.pack("wild", {
        "function_tag:minecraft/tick.json": {"values": ["wild:gate"]},
        "function:wild/gate.mcfunction": "execute if score on wild matches 1 run function wild:tick\n",
        "function:wild/tick.mcfunction": "scoreboard players add age wild 1\n" + "".join(
            f"execute as @e[type={mob},tag=!seen] run function wild:{mob}\n" for mob in MOBS),
        **{f"function:wild/{mob}.mcfunction": "\n".join([
            "tag @s add seen", f'{log} append value {{mob:"{mob}"}}',
            "execute store result storage wild:log rows[-1].t int 1 run scoreboard players get age wild",
            *(f"{log}[-1].{field} set from entity @s {field}" for field in fields)]) + "\n" for mob in MOBS}})


def run(context):
    server = context.server
    client = server.join("alice")
    server.setup("tick rate 200", "gamemode creative alice", "scoreboard objectives add wild dummy")

    def night(x, level, day):
        server.rules(mob_spawning=False)
        server.setup(f"tp alice {x}.5 -60 0.5", f"?difficulty {level}", f"time set {day * 24000 + 18000}")
        server.step(2)
        client.look(0, 0)
        client.rows()
        server.step(80)
        result = [check(server, "difficulty", "time query day", "time query daytime", f"execute if loaded {x + 48} -60 0")]
        for _ in range(8):
            server.setup("?kill @e[type=!player]", "?data remove storage wild:log rows", "scoreboard players set age wild 0")
            server.step(21)
            server.setup("scoreboard players set on wild 1", "gamerule doMobSpawning true")
            server.step(60)
            server.setup("gamerule doMobSpawning false", "scoreboard players set on wild 0")
            result.append(check(server, "scoreboard players get age wild", "execute if entity @e[tag=seen]",
                                "data get storage wild:log rows"))
        return result

    for i, level in enumerate(("peaceful", "easy", "normal", "hard")):
        for j, day in enumerate((3, 63, 64, 68)):
            context.case(f"{level} day {day}", lambda: night(1000 * (1 + 4 * i + j), level, day))
