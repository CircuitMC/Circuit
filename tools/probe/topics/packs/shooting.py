# SPDX-License-Identifier: AGPL-3.0-only
"""One enchantment for each effect that the other scene (packs/effects) leaves out. The bow is drawn for 25 ticks. Of an arrow
only what does not depend on chance is kept: its number, its level of piercing and its course to the nearest five degrees."""
import math
import re

from probekit.survival import dig


def add(v): return {"type": "minecraft:add", "value": v}
def times(v): return {"type": "minecraft:multiply", "factor": v}
def put(v): return {"type": "minecraft:set", "value": v}


RUN = {"type": "minecraft:run_function", "function": "lab:note"}
ARROW = {"condition": "minecraft:match_tool", "predicate": {"items": "minecraft:arrow"}}
PER_LEVEL = {"type": "minecraft:linear", "base": 1, "per_level_above_first": 2}
# The component and what its effects are.
VALUES = {
    "ammo_use": {"none": [add(0)], "free": [put(0)], "free_arrow": [{"effect": put(0), "requirements": ARROW}], "double": [times(2)], "more": [add(3)], "under": [add(-5)]},
    "projectile_count": {"one": [add(1)], "four": [add(4)], "level": [add(PER_LEVEL)], "zero": [put(0)]},
    "projectile_spread": {"alone": [add(20)]},
    "projectile_piercing": {"two": [add(2)], "level": [add(PER_LEVEL)]},
    "trident_return_acceleration": {"one": [add(1)], "three": [add(3)], "half": [add(0.5)]},
    "block_experience": {"none": [put(0)], "more": [add(7)], "triple": [times(3)], "fixed": [put(25)]},
    "mob_experience": {"more": [add(7)], "triple": [times(3)]},
    "equipment_drops": {"sure": [{"enchanted": "attacker", "effect": add(1)}], "never": [{"enchanted": "attacker", "effect": put(0)}],
                        "worn": [{"enchanted": "victim", "effect": add(1)}]},
}


def enchantment(slots, effects):
    return {"description": "x", "supported_items": "#minecraft:enchantable/durability", "weight": 1, "max_level": 5,
            "min_cost": {"base": 1, "per_level_above_first": 1}, "max_cost": {"base": 50, "per_level_above_first": 1},
            "anvil_cost": 1, "slots": slots, "effects": {f"minecraft:{name}": effect for name, effect in effects.items()}}


def prepare(context):
    files = {"function:lab/note.mcfunction": "data modify storage lab:log calls append value {}\n"
             "data modify storage lab:log calls[-1].pos set from entity @s Pos\n"
             "data modify storage lab:log calls[-1].fire set from entity @s Fire\n"
             "execute if entity @s[type=player] run data modify storage lab:log calls[-1].player set value 1b\n"
             "execute if entity @s[type=arrow] run data modify storage lab:log calls[-1].arrow set value 1b\n"
             "execute if entity @s[type=trident] run data modify storage lab:log calls[-1].trident set value 1b\n"
             "execute if block ~ ~ ~ gold_block run data modify storage lab:log calls[-1].gold set value 1b\n"}

    def write(name, slots, **effects):
        files[f"data/lab/enchantment/{name}.json"] = enchantment(slots, effects)

    for component, values in VALUES.items():
        for name, effects in values.items():
            write(f"{component}_{name}", ["any"], **{component: [e if "effect" in e else {"effect": e} for e in effects]})
    write("fan", ["any"], projectile_count=[{"effect": add(4)}], projectile_spread=[{"effect": add(20)}])
    for name, effect in {"quick": add(-0.75), "slow": add(1), "instant": put(0)}.items():
        write(f"charge_{name}", ["any"], crossbow_charge_time=effect)
    write("spawned_run", ["any"], projectile_spawned=[{"effect": RUN}])
    write("spawned_fire", ["any"], projectile_spawned=[{"effect": {"type": "minecraft:ignite", "duration": 7}}])
    write("hit_run", ["any"], hit_block=[{"effect": RUN}])
    write("hit_summon", ["any"], hit_block=[{"effect": {"type": "minecraft:summon_entity", "entity": "minecraft:armor_stand"}}])
    context.server.pack("lab", files)


def run(context):
    server = context.server
    server.setup("fill -12 -60 20 12 -45 20 gold_block")
    alice = server.join("alice")
    server.setup("gamerule doMobLoot true", "gamerule naturalRegeneration false", "difficulty normal", "gamemode survival alice")
    equipment = context.version.can("equipment_field")

    def read(target, path):
        said = " ".join(server.ask(f"data get entity {target} {path}"))
        return said.split("entity data: ", 1)[1] if "entity data: " in said else None

    def log():
        said = " ".join(server.ask("data get storage lab:log calls"))
        return said.split("contents: ", 1)[1] if "contents: " in said else None

    def every(kind, path):
        said = server.ask(f"execute as @e[type={kind}] run data get entity @s {path}")
        return sorted(line.split("entity data: ", 1)[1] for line in said if "entity data: " in line)

    def count(item):
        said = " ".join(server.ask(f"clear alice {item} 0"))
        found = re.search(r"Found (\d+) ", said)
        return int(found[1]) if found else 0

    def clear(tool, *more):
        server.setup("?kill @e[type=!player]", "?clear alice", "?effect clear alice", "data modify storage lab:log calls set value []",
                     "fill -8 -60 -8 8 -50 19 air", "tp alice 0.5 -60 0.5 0 0", "?experience set alice 0 points", "?experience set alice 0 levels",
                     f"item replace entity alice weapon.mainhand with {tool}", *more)
        server.step(8)
        alice.rows()

    def enchanted(item, name, level=1, more=""):
        return f'{item}[enchantments={{"lab:{name}":{level}}}{more}]'

    def courses():
        rows = []
        for motion in every("arrow", "Motion"):
            x, y, z = (float(v.rstrip("d")) for v in motion.strip("[]").split(", "))
            rows.append([5 * round(math.degrees(math.atan2(-x, z)) / 5), round(math.hypot(x, y, z), 0)])
        return sorted(rows)

    def draw(ticks=25):
        alice.use(0, 0)
        server.step(ticks)
        alice.batch(dig())
        alice.request(op="settle")

    def flown(kind="arrow"):
        first = {"courses": courses(), "piercing": every(kind, "PierceLevel"), "pickup": every(kind, "pickup"), "fire": every(kind, "Fire"),
                 "left": count("arrow"), "wear": read("alice", 'SelectedItem.components."minecraft:damage"')}
        server.step(12)
        return {**first, "calls": log(), "stands": every("armor_stand", "Pos"), "flying": len(every(kind, "Pos"))}

    def bow(name, level=1):
        clear(enchanted("bow", name, level), "give alice arrow 20")
        draw()
        return flown()

    def crossbow(name, level=1, ticks=26):
        clear(enchanted("crossbow", name, level), "give alice arrow 20")
        draw(ticks)
        loaded = {"loaded": read("alice", 'SelectedItem.components."minecraft:charged_projectiles"'), "left": count("arrow")}
        if not loaded["loaded"] or loaded["loaded"] == "[]":
            return loaded
        alice.use(0, 0)
        alice.request(op="settle")
        return {**loaded, "shot": flown()}

    SHOT = [f"{component}_{name}" for component in ("ammo_use", "projectile_count", "projectile_spread", "projectile_piercing") for name in VALUES[component]]
    for name in [*SHOT, "fan", "spawned_run", "spawned_fire", "hit_run", "hit_summon"]:
        for level in ((1, 2) if name.endswith("_level") else (1,)):
            context.case(f"bow {name} {level}", lambda: bow(name, level))
            context.case(f"crossbow {name} {level}", lambda: crossbow(name, level))
    for name, trials in (("quick", (8, 9, 10, 11, 12)), ("slow", (26, 44, 45, 46)), ("instant", (1, 2))):
        for ticks in trials:
            context.case(f"charge {name} {ticks}", lambda: crossbow(f"charge_{name}", 1, ticks))

    def trident(name):
        clear(enchanted("trident", name))
        draw(15)
        loyalty = every("trident", "Trident")
        rows = []
        for _ in range(8):
            server.step(5)
            rows.append([every("trident", "Pos"), count("trident")])
        return {"form": loyalty, "way": rows, "calls": log(), "stands": every("armor_stand", "Pos")}
    for name in VALUES["trident_return_acceleration"]:
        context.case(f"trident {name}", lambda: trident(f"trident_return_acceleration_{name}"))
    for name in ("hit_run", "hit_summon", "spawned_run"):
        context.case(f"trident {name}", lambda: trident(name))

    def mine(name, block):
        clear(enchanted("diamond_pickaxe", name), f"setblock 0 -59 2 {block}", "effect give alice haste infinite 100 true")
        alice.send("block_dig", status=0, location={"x": 0, "y": -59, "z": 2}, face=2, sequence=1)
        server.step(1)
        alice.batch(["block_dig", {"status": 2, "location": {"x": 0, "y": -59, "z": 2}, "face": 2, "sequence": 2}])
        alice.request(op="settle")
        found = [every("experience_orb", "Value"), every("experience_orb", "Count")]
        server.step(20)
        return {"orbs": found, "points": " ".join(server.ask("experience query alice points")), "levels": " ".join(server.ask("experience query alice levels"))}
    for name in VALUES["block_experience"]:
        for block in ("sculk", "sculk_sensor", "stone"):   # always 1, always 5, never any
            context.case(f"mine {block} {name}", lambda: mine(f"block_experience_{name}", block))

    def kill(name, wear=""):
        clear(enchanted("iron_sword", name))
        helmet = f'{{id:"minecraft:iron_helmet",count:1{wear}}}'
        worn = (f"equipment:{{head:{helmet}}},drop_chances:{{head:0.0f}}" if equipment
                else f"ArmorItems:[{{}},{{}},{{}},{helmet}],ArmorDropChances:[0f,0f,0f,0f]")
        server.setup(f"summon zombie 0.5 -60 2.5 {{NoAI:1b,Silent:1b,Health:1f,{worn}}}")
        server.step(15)
        for way, packet, params in reversed(alice.rows()):
            if way == "rx" and packet == "spawn_entity":
                alice.send("use_entity", target=params["entityId"], mouse=1, sneaking=False)
                break
        server.step(24)
        return {"items": [i for i in every("item", "Item") if "flesh" not in i],
                "points": " ".join(server.ask("experience query alice points")), "levels": " ".join(server.ask("experience query alice levels")),
                "helmets": count("iron_helmet"), "orbs": every("experience_orb", "Value")}
    for name in VALUES["mob_experience"]:
        context.case(f"kill experience {name}", lambda: kill(f"mob_experience_{name}"))
    for name in ("sure", "never"):
        context.case(f"kill drops {name}", lambda: kill(f"equipment_drops_{name}"))
    context.case("kill drops worn", lambda: kill("ammo_use_none", ',components:{"minecraft:enchantments":{'
                 + ('"lab:equipment_drops_worn":1' if context.version.form("enchantments") == "direct" else 'levels:{"lab:equipment_drops_worn":1}') + "}}"))
