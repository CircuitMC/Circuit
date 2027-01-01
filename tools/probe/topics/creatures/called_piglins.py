# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718. One zombified piglin that always calls for help takes one wound from a player, in six trials.
Each row has the anger and the target of the caller and of the one that came, until a minute after the call.
Read whether the newcomer is angry, for how long, and whether it lets go earlier than the caller.
"""
from probekit import field


def prepare(context):
    field.prepare(context, ("Pos", "Tags", "AngerTime", "AngryAt"), kinds=("zombified_piglin",), targets=True,
                  selectors=("@e[type=zombified_piglin]",))


def run(context):
    s = context.server
    alice = s.join("alice")
    s.setup("tick rate 500", "difficulty hard", "time set midnight", "gamemode survival alice", "effect give alice resistance infinite 4 true",
            "effect give alice fire_resistance infinite 0 true")

    def trial():
        field.clear(s)
        s.rules(mob_spawning=True)
        s.setup("?fill -40 -58 -40 55 -58 55 light[level=12]", "tp alice 2.5 -60 0.5")
        alice.look(0, 0)
        s.step(3)
        s.setup("?kill @e[type=!player]",
                'summon zombified_piglin 0.5 -60 0.5 {attributes:[{id:"minecraft:spawn_reinforcements",base:1.0},{id:"minecraft:max_health",base:1000.0},'
                '{id:"minecraft:movement_speed",base:0.0}],Health:1000f,PersistenceRequired:1b,IsBaby:0b,Tags:["caller"]}')
        return field.measure(context, 1200, actions={3: ("execute as @e[tag=caller] run damage @s 1 player_attack by alice",)})

    for i in range(6):
        context.case(f"run {i}", trial)
