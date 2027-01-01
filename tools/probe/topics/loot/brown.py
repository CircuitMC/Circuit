# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718. Replay the eight salts of creature_deaths in a clean world twice, with no slimes.
A repeatable extra drop would belong to the mooshroom. A clean roll with an unchanged next draw
points to contamination of the earlier row. Preserve the order and item components.
"""
from probekit import ProbeError, field
from probekit.stage import Stage


def prepare(context):
    field.prepare(context, ("Item", "Motion", "Pos"), selectors=("@e[type=item]",))


def run(context):
    s = context.server
    stage = Stage(context, "alice")
    s.setup("tick rate 200", "tp alice 0 -60 -5", "difficulty peaceful")
    enchantment = "{looting:3}" if context.version.form("text_component") == "snbt" else '{levels:{"minecraft:looting":3}}'
    stage.hold("alice", f"iron_sword[enchantments={enchantment}]")

    def death(salt):
        field.clear(s)
        if field.passed(s, "entity @e[type=!player]"):
            raise ProbeError("contaminated arena")
        stage.read()
        animal = stage.summon("mooshroom", .5, -60, 2.5, 'Type:"brown",NoAI:1b,Silent:1b,NoGravity:1b')
        s.setup(f"random reset minecraft:entities/mooshroom {salt} false false",
                f"damage {animal} 10000 player_attack by alice")
        log = field.measure(context, 1)
        s.setup("execute store result storage field:draw n int 1 run random value 1..1000000000 minecraft:entities/mooshroom")
        return {"stacks": stage.drops(), "next": field.data(s, "storage field:draw n"),
                "launch": [row for row in log["rows"] if row["t"] == 0]}

    for i in range(2):
        for salt in range(8):
            context.case(f"salt {salt}, repeat {i}", lambda: death(salt))
