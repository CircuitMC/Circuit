# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718. Eight independent starts per pairing and interval, alternating mirror images.
Target tags identify first choice, retention through the wall, loss on a mode change and reacquisition.
A swap at 60 versus 61 separates the unseen clock's boundary. Holding through 300 implies a
different rule for that prey. HurtTime and the observer's animations distinguish tracking from blows.
"""
from probekit import field


def prepare(context):
    field.prepare(context, (*field.BODY, "Rotation", "AngerTime"), targets=True, events=True)


def run(context):
    s = context.server
    s.join("alice")
    bob = s.join("bob")
    s.setup("tick rate 500", "time set midnight", "gamemode spectator bob", "tp bob 0 -57 6",
            "tag alice add subject", "tag alice add player", "effect give alice resistance infinite 3 true",
            "effect give alice saturation infinite 0 true", "fill -8 -61 -2 8 -56 2 stone hollow")

    def one(actor, prey, delay, i):
        field.clear(s)
        x = (-5.5 if i % 2 else 6.5)
        mode = "creative" if i % 4 < 2 else "spectator"
        s.setup("?gamemode survival alice", f"tp alice {x} -60 0.5", "?effect give alice instant_health 1 5 true",
                "?fill -2 -60 -1 2 -57 1 air",
                f'summon {prey} {1-x} -60 0.5 {{Tags:["subject","{prey}"],NoAI:1b,'
                'attributes:[{id:"minecraft:max_health",base:1024}],Health:1024f}',
                f'summon {actor} 0.5 -60 0.5 {{Tags:["subject","{actor}"],PersistenceRequired:1b,'
                'attributes:[{id:"minecraft:movement_speed",base:0}]}')
        if actor == "skeleton":
            s.setup("item replace entity @e[type=skeleton] weapon.mainhand with bow")
        # Stop movement during acquisition so both opponents remain equally far away.
        end = 60 + delay
        actions = {60: ("fill -2 -60 -1 -2 -57 1 stone", "fill 2 -60 -1 2 -57 1 stone"),
                   end: ("fill -2 -60 -1 -2 -57 1 air", "fill 2 -60 -1 2 -57 1 air",
                         f"attribute @e[type={actor},limit=1] movement_speed base set 0.23"),
                   end + 50: (f"gamemode {mode} alice",), end + 100: ("gamemode survival alice",)}
        return field.measure(context, end + 160, actions=actions, viewers=(bob,), subject=True)

    for actor, prey in (("zombie", "villager"), ("zombie", "iron_golem"), ("skeleton", "iron_golem")):
        for delay in (59, 60, 61, 300):
            for i in range(8):
                context.case(f"{actor} against {prey}, {delay} hidden, run {i}", lambda: one(actor, prey, delay, i))
