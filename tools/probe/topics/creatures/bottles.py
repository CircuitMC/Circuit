# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718. Eight attacks per distance, health, effect and species. Keep the target's actual
health at release. A different potion or volley only with a prior effect means the attack consults
that effect. A change at four health alone tests a health gate. A retaliating throw identifies
eligible non-player targets. A bottle on the ground after a half drink belongs in death loot.
"""
from probekit import field


def prepare(context):
    potion = context.version.name("entity", "thrown_splash_potion")
    field.prepare(context, (*field.BODY, "active_effects", "Item", *field.GEAR), targets=True, events=True,
                  kinds=(potion, "small_fireball", "item", "witch", "blaze"),
                  selectors=("@e[tag=subject]", f"@e[type={potion}]", "@e[type=small_fireball]", "@e[type=item]"))


def run(context):
    s = context.server
    s.join("alice")
    bob = s.join("bob")
    s.setup("tick rate 500", "time set midnight", "gamemode spectator bob", "tp bob 4 -57 4",
            "tag alice add subject", "tag alice add player", "spawnpoint alice 0 -60 0")
    s.rules(natural_regeneration=False, fire_tick=False, immediate_respawn=True)
    still = 'Tags:["subject","caster"],attributes:[{id:"minecraft:movement_speed",base:0}]'

    def one(actor, distance, health, effect, enemy="alice"):
        field.clear(s)
        s.setup("?effect clear alice", "?gamemode survival alice", "tp alice 0.5 -60 0.5",
                "effect give alice instant_health 1 5 true")
        s.step(12)
        if enemy == "alice":
            if health == 4:
                s.setup("damage alice 16 generic")
            # Prevent a lethal hit and keep the measured health through poison ticks.
            s.setup("effect give alice resistance infinite 4 true")
            if effect:
                s.setup(f"effect give alice {effect} infinite 0 true")
        else:
            s.setup("gamemode spectator alice",
                    f'summon {enemy} 0.5 -60 0.5 {{Tags:["subject","{enemy}"],NoAI:1b}}')
        s.setup(f"summon {actor} {distance + .5} -60 0.5 {{{still},NoGravity:1b}}")
        if enemy != "alice":
            s.setup(f"damage @e[type={actor},limit=1] 1 mob_attack by @e[type={enemy},limit=1]")
        return field.measure(context, 100, viewers=(bob,), subject=True)

    def drink():
        field.clear(s)
        s.setup("?gamemode spectator alice", f"summon witch 5 -60 0 {{{still},Health:5f}}")
        path = "equipment.mainhand" if context.version.can("equipment_field") else "HandItems[0]"
        for tick in range(1, 201):
            s.step()
            if field.passed(s, f"data entity @e[type=witch,limit=1] {path}.id"):
                return {"held at": tick, **field.measure(context, 40, viewers=(bob,), actions={
                    16: ("damage @e[type=witch,limit=1] 1000 player_attack by alice",)})}
        return {"no drink by": 200}

    for actor in ("witch", "blaze"):
        for distance in (2, 5, 9):
            for health in (20, 4):
                for effect in (None, "poison", "slowness", "weakness") if actor == "witch" else (None, "fire_resistance"):
                    for i in range(8):
                        context.case(f"{actor} at {distance}, {health} hp, {effect}, run {i}",
                                     lambda: one(actor, distance, health, effect))
        for enemy in ("cow", "iron_golem"):
            for i in range(8):
                context.case(f"{actor} hurt by {enemy}, run {i}", lambda: one(actor, 5, 20, None, enemy))
    for i in range(16):
        context.case(f"drinking witch, run {i}", drink)
