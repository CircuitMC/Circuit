# SPDX-License-Identifier: AGPL-3.0-only
"""One full-strength blow per weapon, level and victim. Healths are read after the blow.

Damage has no random part here, so the differences between levels are exact. Levels above
the normal maximum come from commands. Protection is measured with equal command damage,
knockback with the velocity packet, and wear over a fixed number of hits. Wear under
Unbreaking is random: compare its mean. The attribute cases read values only.
"""
from probekit.survival import Trial, enchant, move

LEVELS = (1, 2, 3, 4, 5, 10, 100, 255)
VICTIMS = ("zombie", "spider", "cow", "drowned", "guardian")


def run(context):
    server = context.server
    trial = Trial(context, "alice", "bob", rate=100)
    alice, bob = trial.players["alice"], trial.players["bob"]
    server.setup("gamerule naturalRegeneration false", "time set midnight")

    def with_level(item, kind, level):
        return item if not level else f"{item}[{enchant(context.version, kind, level)}]"

    def swing(held, target, height=None, off="air"):
        """Strikes the entity with this id after a full charge and steps one turn."""
        server.setup(f"item replace entity alice weapon.mainhand with {held}", f"item replace entity alice weapon.offhand with {off}",
                     f"tp alice 0.5 {-60 + (height or 0)} 0.5 0 0")
        server.step(30)
        if height:
            y = -60 + height
            while y > -59.5:
                y -= .9
                alice.batch(move(.5, max(y, -59.5), .5))
        else:
            alice.batch(move(.5, -60, .5, True))
        alice.rows()
        alice.send("use_entity", target=target, mouse=1, sneaking=False)
        alice.request(op="settle")

    def mob(kind):
        server.setup("?kill @e[type=!player]", "tp bob 20.5 -60 20.5")
        alice.rows()
        server.setup(f'summon {kind} 0.5 -60 2.3 {{NoAI:1b,Silent:1b,PersistenceRequired:1b,attributes:[{{id:"max_health",base:1000d}}],Health:1000f}}')
        for _ in range(10):
            server.step(2)
            for key, packet in trial.packets(alice.rows()):
                if key == "spawn_entity" and packet["type"] == kind:
                    return packet["entityId"]
        raise RuntimeError(f"{kind} did not appear")

    def blow(item, kind, level, victim, height=None):
        target = mob(victim)
        swing(with_level(item, kind, level), target, height)
        server.step(1)
        found = trial.entities(victim, ("Health", "Fire", "Motion", "active_effects"))[0]
        return [level, round(1000 - found["Health"], 4), found.get("Fire"), found["Motion"],
                [[e["id"], e.get("amplifier", 0)] for e in found.get("active_effects") or ()]]

    for kind in ("sharpness", "smite", "bane_of_arthropods", "knockback", "fire_aspect"):
        for victim in VICTIMS if kind != "knockback" else ("cow",):
            context.case(f"{kind} against {victim}", lambda: [blow("iron_sword", kind, level, victim) for level in (0, *LEVELS)])
    context.case("impaling", lambda: [[victim, blow("trident", "impaling", level, victim)]
                                      for victim in ("cow", "drowned", "guardian") for level in (0, 1, 3, 5, 255)])
    for height in (0, 1.6, 4, 9, 20):
        context.case(f"density falling {height}", lambda: [blow("mace", "density", level, "cow", height) for level in (0, 1, 3, 5, 255)])

    def fight(held, armor=(), sprint=False):
        server.setup("?kill @e[type=!player]", "?clear bob", "effect give bob instant_health 1 9", "tp bob 0.5 -60 2.3 180 0")
        for slot, item in armor:
            server.setup(f"item replace entity bob armor.{slot} with {item}")
        server.step(2)
        trial.events()
        swing(held, bob.entity)
        server.step(1)
        now = trial.data("bob", ("Health", "Fire"))
        return [now["Health"], now["Fire"], [e[1]["velocity"] for e in trial.events("bob")["bob"] if e[0] == "entity_velocity"]]

    full = [("head", "iron_helmet"), ("chest", "iron_chestplate"), ("legs", "iron_leggings"), ("feet", "iron_boots")]
    context.case("breach", lambda: [[level, fight(with_level("mace", "breach", level), full)] for level in (0, 1, 2, 3, 4, 7, 255)])
    context.case("breach without armor", lambda: [[level, fight(with_level("mace", "breach", level))] for level in (0, 4)])
    context.case("knockback on a player", lambda: [[level, fight(with_level("stick", "knockback", level))] for level in (0, 1, 2, 5)])

    def guarded(pieces, damage):
        server.setup("?kill @e[type=!player]", "?clear bob", "effect give bob instant_health 1 9", "tp bob 0.5 -60 2.3 180 0")
        for slot, item in pieces:
            server.setup(f"item replace entity bob armor.{slot} with {item}")
        server.step(25)
        server.setup(f"?damage bob {damage}")
        return trial.data("bob", ("Health",))["Health"]

    harms = {"protection": ("10 generic", "10 mob_attack", "10 out_of_world", "10 starve", "10 sonic_boom"),
             "fire_protection": ("10 lava", "10 on_fire", "10 in_fire", "10 fireball", "10 mob_attack"),
             "blast_protection": ("10 explosion", "10 player_explosion", "10 fireworks", "10 mob_attack"),
             "projectile_protection": ("10 arrow", "10 trident", "10 thrown", "10 fireball", "10 wither_skull", "10 mob_attack"),
             "feather_falling": ("10 fall", "10 ender_pearl", "10 stalagmite", "10 mob_attack")}
    for kind, ways in harms.items():
        for way in ways:
            context.case(f"{kind} against {way}", lambda: [[level, guarded([("feet", with_level("leather_boots", kind, level))], way)]
                                                            for level in (0, 1, 2, 3, 4, 10, 255)])
    context.case("four pieces of protection", lambda: [[level, guarded([(s, with_level("leather_" + p, "protection", level)) for s, p in
                 (("head", "helmet"), ("chest", "chestplate"), ("legs", "leggings"), ("feet", "boots"))], "19 generic")]
                                                       for level in (1, 2, 3, 4, 5, 6)])

    KEYS = {"aqua_affinity": ("submerged_mining_speed", "iron_helmet", "armor.head"), "respiration": ("oxygen_bonus", "iron_helmet", "armor.head"),
            "depth_strider": ("water_movement_efficiency", "iron_boots", "armor.feet"), "swift_sneak": ("sneaking_speed", "iron_leggings", "armor.legs"),
            "efficiency": ("mining_efficiency", "iron_pickaxe", "weapon.mainhand"), "sweeping_edge": ("sweeping_damage_ratio", "iron_sword", "weapon.mainhand"),
            "fire_protection": ("burning_time", "iron_boots", "armor.feet"),
            "blast_protection": ("explosion_knockback_resistance", "iron_boots", "armor.feet"),
            "soul_speed": ("movement_speed", "iron_boots", "armor.feet")}

    def attribute(kind):
        key, item, slot = KEYS[kind]
        rows = []
        for level in (0, *LEVELS):
            server.setup("?clear alice", f"item replace entity alice {slot} with {with_level(item, kind, level)}")
            server.step(2)
            rows.append([level, server.ask(f"attribute alice {key} get")[0].split(" is ")[-1]])
        return rows

    for kind in KEYS:
        context.case(f"attribute of {kind}", lambda: attribute(kind))

    def wear(item, level, slot="armor.chest", hits=40):
        server.setup("?clear bob", f"item replace entity bob {slot} with {with_level(item, 'unbreaking', level)}")
        for _ in range(hits):
            server.setup("effect give bob instant_health 1 9", "?damage bob 4 mob_attack")
            server.step(21)
        found = trial.data("bob", ("Inventory",))
        text = str(found)
        return text[text.find("minecraft:damage"):][:24] if "minecraft:damage" in text else "unworn"

    for level in (0, 1, 3, 255):
        context.case(f"unbreaking {level} on armor", lambda: wear("iron_chestplate", level))
