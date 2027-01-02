# SPDX-License-Identifier: AGPL-3.0-only
"""One enchantment for each effect, with nothing else in it. A player strikes a pig of 500 health with an iron sword, charged
and uncharged, or wears a chestplate. Functions of the pack write down who ran them and where."""
import re

LINEAR = {"type": "minecraft:linear", "base": 2, "per_level_above_first": 1}


def add(v): return {"type": "minecraft:add", "value": v}
def times(v): return {"type": "minecraft:multiply", "factor": v}
def put(v): return {"type": "minecraft:set", "value": v}
def drop(v): return {"type": "minecraft:remove_binomial", "chance": v}
def every(*effects): return {"type": "minecraft:all_of", "effects": list(effects)}


VALUES = {"none": [], "add": [add(4)], "add_level": [add(LINEAR)], "times": [times(3)], "put": [put(10)], "drop": [drop(1)], "zero": [put(0)],
          "under": [add(-3)], "every": [every(add(4), times(2))], "two": [times(2), add(3)], "two_back": [add(3), times(2)],
          "fraction": [times({"type": "minecraft:fraction", "numerator": 1, "denominator": 4})]}
# The component, what is done and what of it is tried.
MEASURED = {"damage": VALUES, "knockback": {k: VALUES[k] for k in ("none", "add", "times", "put", "two_back", "under")},
            "armor_effectiveness": {k: VALUES[k] for k in ("none", "zero", "fraction", "under")},
            "damage_protection": VALUES, "item_damage": VALUES}
RUN = {"type": "minecraft:run_function", "function": "lab:note"}
SOUND = {"type": "minecraft:play_sound", "sound": "minecraft:block.note_block.bell", "volume": 1, "pitch": 1}
DUST = {"type": "minecraft:spawn_particles", "particle": {"type": "minecraft:heart"},
        "horizontal_position": {"type": "in_bounding_box"}, "vertical_position": {"type": "in_bounding_box"},
        "horizontal_velocity": {"base": 0}, "vertical_velocity": {"base": 0}, "speed": 0}
STONE = {"type": "minecraft:simple_state_provider", "state": {"Name": "minecraft:gold_block"}}
ACTIONS = {
    "run": RUN, "run_missing": {"type": "minecraft:run_function", "function": "lab:nope"},
    "potion": {"type": "minecraft:apply_mob_effect", "to_apply": "minecraft:speed", "min_duration": 5, "max_duration": 5,
               "min_amplifier": 1, "max_amplifier": 1},
    "sound": SOUND, "dust": DUST, "summon": {"type": "minecraft:summon_entity", "entity": "minecraft:armor_stand"},
    "summon_team": {"type": "minecraft:summon_entity", "entity": "minecraft:armor_stand", "join_team": True},
    "block": {"type": "minecraft:replace_block", "block_state": STONE, "offset": [0, 2, 0]},
    "block_replaced": {"type": "minecraft:replace_block", "block_state": STONE, "offset": [0, -1, 0],
                       "predicate": {"type": "minecraft:matching_blocks", "blocks": "minecraft:grass_block"}},
    "disk": {"type": "minecraft:replace_disk", "block_state": STONE, "offset": [0, -1, 0], "radius": 2, "height": 1,
             "predicate": {"type": "minecraft:matching_blocks", "blocks": "minecraft:grass_block"}},
    "property": {"type": "minecraft:set_block_properties", "properties": {"snowy": "true"}, "offset": [0, -1, 0]},
    "hurt": {"type": "minecraft:damage_entity", "damage_type": "minecraft:magic", "min_damage": 2, "max_damage": 2},
    "wear": {"type": "minecraft:change_item_damage", "amount": 3}, "mend": {"type": "minecraft:change_item_damage", "amount": -3},
    "fire": {"type": "minecraft:ignite", "duration": 4},
    "blast": {"type": "minecraft:explode", "attribute_to_user": False, "radius": 2, "create_fire": False, "block_interaction": "none",
              "small_particle": {"type": "minecraft:explosion"}, "large_particle": {"type": "minecraft:explosion_emitter"},
              "sound": "minecraft:entity.generic.explode"},
    "all": {"type": "minecraft:all_of", "effects": [RUN, {"type": "minecraft:ignite", "duration": 1}, RUN]},
}


def entity(**predicate): return {"condition": "minecraft:entity_properties", "entity": "this", "predicate": predicate}


TESTS = {
    "on_ground": entity(flags={"is_on_ground": True}), "sneaking": entity(flags={"is_sneaking": True}),
    "biome": {"condition": "minecraft:location_check", "predicate": {"biomes": "minecraft:plains"}},
    "stepping": entity(stepping_on={"block": {"blocks": "minecraft:grass_block"}}),
    "every_five": entity(periodic_tick=5), "level": {"condition": "minecraft:value_check", "value": {"type": "minecraft:enchantment_level",
                                                    "amount": {"type": "minecraft:linear", "base": 1, "per_level_above_first": 1}}, "range": 2},
    "worn": entity(equipment={"chest": {"items": "minecraft:iron_chestplate"}}), "never": {"condition": "minecraft:random_chance", "chance": 0},
    "always": {"condition": "minecraft:random_chance", "chance": 1},
    "not_sneaking": {"condition": "minecraft:inverted", "term": entity(flags={"is_sneaking": True})},
}
SWIFT = {"type": "minecraft:attribute", "id": "lab:fast", "attribute": "minecraft:movement_speed", "amount": 0.2, "operation": "add_value"}


def enchantment(slots, effects):
    return {"description": "x", "supported_items": "#minecraft:enchantable/durability", "weight": 1, "max_level": 5,
            "min_cost": {"base": 1, "per_level_above_first": 1}, "max_cost": {"base": 50, "per_level_above_first": 1},
            "anvil_cost": 1, "slots": slots, "effects": {f"minecraft:{name}": effect for name, effect in effects.items()}}


def prepare(context):
    files = {"function:lab/note.mcfunction": "data modify storage lab:log calls append value {}\n"
             "data modify storage lab:log calls[-1].pos set from entity @s Pos\n"
             "execute store result storage lab:log calls[-1].turn int 1 run time query gametime\n"
             "execute if entity @s[type=player] run data modify storage lab:log calls[-1].player set value 1b\n"}

    def add_(name, slots, **effects):
        files[f"data/lab/enchantment/{name}.json"] = enchantment(slots, effects)

    for component, values in MEASURED.items():
        for name, effects in values.items():
            add_(f"{component}_{name}", ["any"], **{component: [{"effect": e} for e in effects]})
    for name, effect in ACTIONS.items():
        add_(f"tick_{name}", ["chest"], tick=[{"effect": effect}])
        add_(f"strike_{name}", ["mainhand"], post_attack=[{"enchanted": "attacker", "affected": "victim", "effect": effect}])
    for name in ("run", "potion", "fire", "hurt", "wear"):
        add_(f"self_{name}", ["mainhand"], post_attack=[{"enchanted": "attacker", "affected": "attacker", "effect": ACTIONS[name]}])
        add_(f"reply_{name}", ["chest"], post_attack=[{"enchanted": "victim", "affected": "attacker", "effect": ACTIONS[name]}])
        add_(f"place_{name}", ["chest"], location_changed=[{"effect": ACTIONS[name]}])
    add_("place_swift", ["chest"], location_changed=[{"effect": SWIFT, "requirements": TESTS["stepping"]}])
    for name, test in TESTS.items():
        add_(f"test_{name}", ["chest"], tick=[{"effect": RUN, "requirements": test}])
    context.server.pack("lab", files)


def run(context):
    server = context.server
    alice = server.join("alice", want={"sound_effect", "entity_sound_effect", "world_particles"})
    server.setup("gamerule doMobLoot false", "gamerule naturalRegeneration false", "gamerule doImmediateRespawn true", "difficulty normal",
                 "team add red", "team join red alice", "gamemode survival alice", "attribute alice minecraft:max_health base set 100")

    def read(target, path):
        said = " ".join(server.ask(f"data get entity {target} {path}"))
        return said.split("entity data: ", 1)[1] if "entity data: " in said else None

    def log():
        said = " ".join(server.ask("data get storage lab:log calls"))
        return said.split("contents: ", 1)[1] if "contents: " in said else None

    def clear():
        server.setup("?kill @e[type=!player]", "?clear alice", "?effect clear alice", "data modify storage lab:log calls set value []",
                     "fill -8 -60 -8 8 -50 8 air", "fill -8 -61 -8 8 -61 8 grass_block", "tp alice 0.5 -60 0.5 0 0",
                     "effect give alice instant_health 1 10 true")
        server.step(12)
        server.setup("?effect clear alice")
        alice.rows()

    def target(kind="pig", more=""):
        server.setup(f"summon {kind} 0.5 -60 2.5 {{NoAI:1b,Silent:1b,Health:500f,Tags:[\"t\"],PersistenceRequired:1b,"
                     f"attributes:[{{id:\"minecraft:max_health\",base:500d}}]{more}}}")
        server.step(1)
        for kind_, packet, params in reversed(alice.rows()):
            if kind_ == "rx" and packet == "spawn_entity":
                return params["entityId"]
        raise RuntimeError("no target")

    def heard():
        names = []
        for way, packet, params in alice.rows():
            if way == "rx" and packet in ("sound_effect", "entity_sound_effect", "world_particles"):
                names.append([packet, params.get("sound") or params.get("particle"), params.get("x"), params.get("y"), params.get("z")])
        return [n for n in names if re.search("bell|heart|explo", str(n)) or n[0] == "world_particles"][:12]

    def strike(name, level=1, kind="pig", more="", wait=30, blows=1):
        clear()
        victim = target(kind, more)
        server.setup(f'item replace entity alice weapon.mainhand with iron_sword[enchantments={{"lab:{name}":{level}}}]')
        server.step(wait)
        rows = []
        for _ in range(blows):
            alice.send("use_entity", target=victim, mouse=1, sneaking=False)
            server.step(1)
            rows.append({key: read("@e[tag=t,limit=1]", path) for key, path in
                         (("health", "Health"), ("motion", "Motion"), ("fire", "Fire"), ("effects", "active_effects"))})
            rows[-1]["sword"] = read("alice", "SelectedItem")
        return {"blows": rows, "calls": log(), "self": around(), "heard": heard()}

    def around():
        return {"health": read("alice", "Health"), "fire": read("alice", "Fire"), "effects": read("alice", "active_effects"),
                "stands": " ".join(server.ask("execute if entity @e[type=armor_stand]")), "team": " ".join(server.ask("team list red")),
                "stand": read("@e[type=armor_stand,limit=1]", "Pos"),
                "gold": " ".join(server.ask("fill -8 -61 -8 8 -50 8 glass replace gold_block")),
                "snowy": " ".join(server.ask("fill -8 -61 -8 8 -61 8 glass replace grass_block[snowy=true]"))}

    def wear(name, level=1, ticks=10, before=(), move=False):
        clear()
        server.setup(*before, f'item replace entity alice armor.chest with iron_chestplate[damage=100,enchantments={{"lab:{name}":{level}}}]')
        server.step(ticks)
        first = {"calls": log(), **around(), "heard": heard(), "speed": " ".join(server.ask("attribute alice movement_speed get 1000"))}
        chest = read("alice", "equipment.chest" if context.version.can("equipment_field") else "Inventory")
        if not move:
            return {**first, "chest": chest}
        server.setup("tp alice 3.5 -60 0.5", "setblock 3 -61 0 stone")
        server.step(3)
        return {**first, "chest": chest, "moved": {"calls": log(), **around(),
                "speed": " ".join(server.ask("attribute alice movement_speed get 1000"))}}

    for name in VALUES:
        for level in ((1, 3) if name == "add_level" else (1,)):
            context.case(f"damage {name} {level}", lambda: strike(f"damage_{name}", level, blows=2))
            context.case(f"wear {name} {level}", lambda: strike(f"item_damage_{name}", level))

            def protected():
                clear()
                server.setup(f'item replace entity alice armor.chest with iron_chestplate[enchantments={{"lab:damage_protection_{name}":{level}}}]')
                server.step(2)
                server.setup("damage alice 20 minecraft:mob_attack")
                server.step(1)
                return read("alice", "Health")
            context.case(f"protection {name} {level}", protected)
    armor = (',equipment:{chest:{id:"minecraft:diamond_chestplate",count:1},legs:{id:"minecraft:diamond_leggings",count:1}}'
             if context.version.can("equipment_field") else
             ',ArmorItems:[{},{id:"minecraft:diamond_leggings",count:1},{id:"minecraft:diamond_chestplate",count:1},{}]')
    for name in MEASURED["armor_effectiveness"]:
        context.case(f"armor {name}", lambda: strike(f"armor_effectiveness_{name}", 1, "zombie", armor))
    for name in MEASURED["knockback"]:
        context.case(f"knockback {name}", lambda: strike(f"knockback_{name}"))
    for name in ACTIONS:
        context.case(f"tick {name}", lambda: wear(f"tick_{name}"))
        context.case(f"strike {name}", lambda: strike(f"strike_{name}"))
    for name in ("run", "potion", "fire", "hurt", "wear"):
        context.case(f"self {name}", lambda: strike(f"self_{name}"))

        def reply():
            clear()
            target("zombie")
            server.setup(f'item replace entity alice armor.chest with iron_chestplate[damage=100,enchantments={{"lab:reply_{name}":1}}]')
            server.step(2)
            server.setup("damage alice 2 minecraft:mob_attack by @e[tag=t,limit=1]")
            server.step(1)
            return {"calls": log(), "health": read("@e[tag=t,limit=1]", "Health"), "effects": read("@e[tag=t,limit=1]", "active_effects"),
                    "fire": read("@e[tag=t,limit=1]", "Fire"), "self": around()}
        context.case(f"reply {name}", reply)
        context.case(f"place {name}", lambda: wear(f"place_{name}", move=True))
    context.case("place swift", lambda: wear("place_swift", move=True))
    for name in TESTS:
        context.case(f"test {name}", lambda: wear(f"test_{name}", 2 if name == "level" else 1, ticks=12))
