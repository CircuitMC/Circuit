# SPDX-License-Identifier: AGPL-3.0-only
"""Each equipment comparison once. Knockback repetitions and seed in the definition.

If a stripped sword matches the fist, use the attribute component instead of the
weapon's identity. Compare replacement armor with plain armor and no armor. The
pack replaces Protection with ten points against zombies and Blast Protection with
ten against the mace_smash tag. A selective reduction identifies the predicate's
attacker and type. Compare real smashes with ordinary mace hits and command damage.
Compare velocity distributions for zero, one and four pieces to distinguish partial
impulse reduction from a chance of no knockback. Use death keys for physical kills.
"""
from probekit.survival import Trial, enchant, move, respawn

CUSTOM = 'iron_chestplate[attribute_modifiers=[{type:"armor",id:"t:guard",amount:16,operation:"add_value",slot:"chest"}]]'


def prepare(context):
    def gear(condition):
        return {"description": "Trial", "supported_items": "minecraft:leather_chestplate", "weight": 1,
                "max_level": 1, "min_cost": {"base": 1, "per_level_above_first": 1},
                "max_cost": {"base": 20, "per_level_above_first": 1}, "anvil_cost": 1, "slots": ["chest"],
                "effects": {"minecraft:damage_protection": [{"effect": {"type": "minecraft:add", "value": 10},
                                                             "requirements": condition}]}}
    context.server.pack("armor", {
        "data/t/tags/damage_type/smash.json": {"values": ["minecraft:mace_smash"]},
        "data/minecraft/enchantment/protection.json": gear({
            "condition": "minecraft:entity_properties", "entity": "attacker", "predicate": {"type": "minecraft:zombie"}}),
        "data/minecraft/enchantment/blast_protection.json": gear({
            "condition": "minecraft:damage_source_properties", "predicate": {"tags": [{"id": "t:smash", "expected": True}]}})})


def run(context):
    server = context.server
    trial = Trial(context, "alice", "bob", "watch", rate=60)
    alice, bob = trial.players["alice"], trial.players["bob"]
    server.setup("time set midnight", "gamerule naturalRegeneration false",
                 "summon zombie 4.5 -60 2.5 {NoAI:1b,PersistenceRequired:1b}",
                 "summon skeleton 4.5 -60 3.5 {NoAI:1b,PersistenceRequired:1b}")
    zombie, smash = ("leather_chestplate[" + enchant(context.version, key, 1) + "]"
                     for key in ("protection", "blast_protection"))

    def strike(item, armor="air", fall=False, command=None, pieces=0, lethal=False):
        server.setup("?clear alice", "?clear bob", "effect give bob instant_health 1 9",
                     "tp bob 0.5 -60 2.5 180 0", f"tp alice 0.5 {-55 if fall else -60} 0.5 0 0",
                     f"item replace entity alice weapon.mainhand with {item}",
                     f"item replace entity bob armor.chest with {armor}")
        for slot, part in (("chest", "chestplate"), ("legs", "leggings"), ("head", "helmet"), ("feet", "boots"))[:pieces]:
            server.setup(f"item replace entity bob armor.{slot} with netherite_{part}")
        server.step(65 if lethal or fall else 25)
        if lethal:
            server.setup("damage bob 19 generic")
            server.step(12)
        alice.rows()
        if fall:
            for height in (-55.2, -56, -57, -58, -59):
                alice.batch(move(.5, height, .5))
                server.step()
        else:
            alice.batch(move(.5, -60, .5, True))
        trial.events()
        before = trial.data("bob", ("Health", "Inventory"))
        source = trial.data("alice", ("Pos", context.version.name("player_field", "fall_distance"), "Inventory"))
        if item == "wind_charge":
            alice.use(0, 0)
            alice.request(op="settle")
            server.step(4)
        elif command:
            server.setup(f"damage bob 10 {command}")
        else:
            alice.send("use_entity", target=bob.entity, mouse=1, sneaking=False)
            alice.request(op="settle")
        server.step()
        result = {"source": source, "before": before, "after": trial.data("bob", ("Health", "Motion", "Inventory")),
                  "events": trial.events()}
        if result["after"]["Health"] <= 0:
            respawn(bob)
            server.step(65)
        return result

    for item in ("air", "iron_sword", "iron_sword[!attribute_modifiers]"):
        for armor in ("air", "iron_chestplate", CUSTOM):
            context.case(f"{item} against {armor}", lambda: strike(item, armor))
    for armor in ("leather_chestplate", zombie, smash):
        for source in ("mob_attack by @e[type=zombie,limit=1]", "mob_attack by @e[type=skeleton,limit=1]",
                       "player_attack by alice", "mace_smash by alice"):
            context.case(f"{source} against {armor}", lambda: strike("mace", armor, command=source))
        for falling in (False, True):
            context.case(f"physical mace falling {falling} against {armor}", lambda: strike("mace", armor, falling))
    context.case("lethal physical smash", lambda: strike("mace", fall=True, lethal=True))
    context.case("lethal direct wind charge", lambda: strike("wind_charge", lethal=True))
    for count in (0, 1, 4):
        context.case(f"netherite pieces {count}", lambda: [strike("iron_sword", pieces=count)
                                                          for _ in range(context.data["defaults"]["hits"])])
