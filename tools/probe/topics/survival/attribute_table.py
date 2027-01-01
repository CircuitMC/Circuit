# SPDX-License-Identifier: AGPL-3.0-only
"""Asks every living kind for the base of every attribute.

A number is the base, null means that the kind lacks the attribute. Horses, donkeys, mules and
llamas draw some bases at birth, so those rows differ between runs.
"""
from probekit.survival import Trial

KEYS = ("armor", "armor_toughness", "attack_damage", "attack_knockback", "attack_speed", "block_break_speed",
        "block_interaction_range", "burning_time", "camera_distance", "explosion_knockback_resistance",
        "entity_interaction_range", "fall_damage_multiplier", "flying_speed", "follow_range", "gravity", "jump_strength",
        "knockback_resistance", "luck", "max_absorption", "max_health", "mining_efficiency", "movement_efficiency",
        "movement_speed", "oxygen_bonus", "safe_fall_distance", "scale", "sneaking_speed", "spawn_reinforcements",
        "step_height", "submerged_mining_speed", "sweeping_damage_ratio", "tempt_range", "water_movement_efficiency",
        "waypoint_transmit_range", "waypoint_receive_range")
KINDS = ("allay armadillo armor_stand axolotl bat bee blaze bogged breeze camel cat cave_spider chicken cod cow creaking "
         "creeper dolphin donkey drowned elder_guardian ender_dragon enderman endermite evoker fox frog ghast giant "
         "glow_squid goat guardian happy_ghast hoglin horse husk illusioner iron_golem llama magma_cube mooshroom mule ocelot "
         "panda parrot phantom pig piglin piglin_brute pillager polar_bear pufferfish rabbit ravager salmon sheep shulker "
         "silverfish skeleton skeleton_horse slime sniffer snow_golem spider squid stray strider tadpole trader_llama "
         "tropical_fish turtle vex villager vindicator wandering_trader warden witch wither wither_skeleton wolf zoglin "
         "zombie zombie_horse zombie_villager zombified_piglin").split()


def run(context):
    server = context.server
    Trial(context, "alice", rate=100)
    server.setup("gamerule doMobLoot false", "difficulty normal", "time set midnight")

    def bases(kind):
        server.setup("?kill @e[type=!player]")
        server.step(1)
        server.setup(f"?summon {kind} 8.5 -60 8.5 {{PersistenceRequired:1b,NoAI:1b,Tags:[\"m\"]}}")
        row = {}
        for key in KEYS:
            answer = " ".join(server.ask(f"attribute @e[tag=m,limit=1] {key} base get"))
            row[key] = float(answer.rsplit(" ", 1)[1]) if answer.startswith("Base value") else None if "no attribute" in answer else answer
        return row

    for kind in KINDS:
        context.case(kind, lambda: bases(kind))
