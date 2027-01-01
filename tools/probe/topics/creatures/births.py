# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718, full moon at midnight. A summon without data gives a mob the random traits of its birth.
Each batch of 1,000 is read and removed within the same turn, so nothing has moved or met anything.
A case gives for each varying trait the count of each value, or for a continuous one its quantiles.
"joint" counts age, gear and riders together. Day 64 has the higher local difficulty, day 0 the lower.
A lone chicken beside a zombie tests whether a small zombie takes one that is already there. The cages
and the biome of spiders or zombies alone check whether other births follow the same odds.
"""
from collections import Counter

from probekit import field

BATCH = 1000
NAMED = ("zombie", "spider")
ARMED = ("husk", "drowned", "zombie_villager", "zombified_piglin", "skeleton", "stray", "bogged", "wither_skeleton",
         "cave_spider", "piglin", "pillager", "vindicator")
OTHERS = ("strider", "hoglin", "zoglin", "piglin_brute", "evoker", "witch", "vex", "ravager", "creeper", "slime",
          "magma_cube", "phantom", "enderman", "silverfish", "guardian", "blaze", "cow", "pig", "sheep", "chicken",
          "mooshroom", "goat", "rabbit", "fox", "wolf", "cat", "ocelot", "parrot", "panda", "polar_bear", "horse",
          "donkey", "mule", "llama", "trader_llama", "camel", "armadillo", "bee", "turtle", "frog", "axolotl",
          "dolphin", "salmon", "tropical_fish", "pufferfish", "squid", "villager", "skeleton_horse", "zombie_horse")
SLOTS = {"HandItems": ("mainhand", "offhand"), "ArmorItems": ("feet", "legs", "chest", "head"),
         "HandDropChances": ("mainhand", "offhand"), "ArmorDropChances": ("feet", "legs", "chest", "head")}
IGNORED = ("UUID", "Pos", "Rotation", "Motion", "Brain", "Tags", "Offers", "Inventory", "HurtByTimestamp", "fall_distance",
           "FallDistance", "HomePosX", "HomePosY", "HomePosZ", "TravelPosX", "TravelPosY", "TravelPosZ", "AX", "AY", "AZ",
           "anchor_pos", "Owner", "OnGround", "gossips", "Gossips", "Xp", "last_hurt_by_mob")


def prepare(context):
    biome = {"has_precipitation": False, "temperature": .8, "downfall": .4, "spawn_costs": {}, "carvers": [], "features": [],
             "effects": {"fog_color": 12638463, "sky_color": 7907327, "water_color": 4159204, "water_fog_color": 329011}}
    # Saved data names the kind of a passenger but not that of the body itself.
    def keep(kinds):
        return "\n".join(["data modify storage field:tmp r set from entity @s",
                          *(f'execute if entity @s[type={kind}] run data modify storage field:tmp r.id set value "minecraft:{kind}"'
                            for kind in kinds), "data modify storage field:log rows append from storage field:tmp r"]) + "\n"

    def take(name):
        return ["execute as @e[type=!player] on passengers run tag @s add rider",
                f"execute as @e[type=!player,tag=!rider,tag=!counted] run function field:{name}",
                "tag @e[type=!player] add counted"]
    spots = [f"{x}.5 -60 {z}.5" for x in range(-16, 24) for z in range(-12, 28)][:BATCH]
    files = {"function:field/keep.mcfunction": keep((*NAMED, "strider", "chicken"))}
    for kind in (*NAMED, *ARMED, *OTHERS):
        files[f"function:field/{kind}.mcfunction"] = "\n".join([f"summon {kind} {at}" for at in spots] + take(f"keep_{kind}")) + "\n"
        files[f"function:field/keep_{kind}.mcfunction"] = keep(dict.fromkeys((kind, "chicken")))
    files |= {f"data/field/worldgen/biome/{kind}.json": {**biome, "spawners": {
        "monster": [{"type": f"minecraft:{kind}", "weight": 1, "minCount": 4, "maxCount": 4}]}} for kind in NAMED}
    context.server.pack("field", {**files,
        "function_tag:minecraft/tick.json": {"values": ["field:gate"]},
        "function:field/gate.mcfunction": "execute if data storage field:log running run function field:turn\n",
        "function:field/turn.mcfunction": "\n".join([
            *take("keep"), 'execute as @e[type=!player,tag=counted,tag=!old] at @s run tp @s ~ ~200 ~',
            "kill @e[type=!player,tag=counted,tag=!old]", "tag @e[tag=counted] add old"]) + "\n"})


def flat(tag, path, out):
    """Every leaf under its path. Gear gets one name of slot in both layouts, and one line per stack."""
    if isinstance(tag, dict):
        if "id" in tag and ("count" in tag or "Count" in tag):
            parts = tag.get("components", {})
            chants = parts.get("minecraft:enchantments", {})
            chants = chants.get("levels", chants)
            out[path] = tag["id"].removeprefix("minecraft:")
            out[path + ".enchantments"] = " ".join(f"{k.removeprefix('minecraft:')}={v}" for k, v in sorted(chants.items()))
            if rest := {k: v for k, v in parts.items() if k != "minecraft:enchantments"}:
                out[path + ".components"] = str(rest)
            return
        for key, value in tag.items():
            if key == "Passengers":
                for i, rider in enumerate(value):
                    flat(rider, f"{path}rider{i}.", out)
            elif key == "attributes":
                for entry in value:
                    name = f"{path}attribute.{entry['id'].removeprefix('minecraft:')}"
                    out[name] = entry["base"]
                    for change in entry.get("modifiers", ()):
                        out[f"{name}.{change['id'].removeprefix('minecraft:')}"] = change["amount"]
            elif key in SLOTS:
                kind = "drop_chances" if "Chances" in key else "equipment"
                for slot, item in zip(SLOTS[key], value):
                    flat(item, f"{path}{kind}.{slot}", out)
            elif key not in IGNORED:
                flat(value, path + key + ("." if isinstance(value, dict) and not {"id", "count"} <= set(value) else ""), out)
    elif isinstance(tag, (list, tuple)):
        out[path] = str(tag)
    else:
        out[path] = tag


def traits(rows):
    bodies, joint = [], Counter()
    for row in rows:
        body = {}
        flat(row, "", body)
        bodies.append(body)
        gear = [body[k] for k in sorted(body) if k.startswith("equipment.") and k.count(".") == 1]
        riders = [f"{body[k].removeprefix('minecraft:')}{' small' if body.get(k[:-2] + 'IsBaby') or body.get(k[:-2] + 'Age', 0) < 0 else ''}"
                  for k in sorted(body) if k.endswith("rider0.id")]
        joint[" ".join([body["id"].removeprefix("minecraft:"), *(["small"] if body.get("IsBaby") or body.get("Age", 0) < 0 else []),
                        *(["picks"] if body.get("CanPickUpLoot") else []), *gear, *(["under"] + riders if riders else [])])] += 1
    result = {}
    for key in sorted({key for body in bodies for key in body}):
        values = [body.get(key) for body in bodies]
        counts = Counter(values)
        numbers = sorted(v for v in values if isinstance(v, (int, float)))
        if len(counts) == 1:
            result[key] = {"all": values[0]}
        elif len(counts) > 64 and numbers:
            n = len(numbers)
            result[key] = {"n": n, "mean": sum(numbers) / n, "quantiles": [numbers[(n - 1) * i // 20] for i in range(21)]}
        else:
            result[key] = {"counts": sorted(([v, n] for v, n in counts.items()), key=lambda entry: -entry[1])}
    return {"n": len(bodies), "joint": sorted(joint.items(), key=lambda entry: -entry[1]), "traits": result}


def run(context, places=False):
    s = context.server
    alice = s.join("alice")
    s.setup("tick rate 1000", "gamemode creative alice", "tp alice 4.5 -40 4.5", "data modify storage field:log rows set value []")
    s.step(10)

    def rows():
        found = field.read_log(s, True).get("rows", [])
        s.setup("data modify storage field:log rows set value []")
        return [row for row in found if "id" in row]

    def born(kind, level, total, day=64, before=()):
        s.setup(f"?difficulty {level}", f"time set {day * 24000 + 18000}")
        found = []
        for _ in range(0, total, BATCH):
            s.setup(*before, f"function field:{kind}")
            found += rows()
            s.setup("?kill @e[type=!player]")
            s.step(21)
        return traits([row for row in found if row["id"] == f"minecraft:{kind}" or row.get("Passengers")])

    def natural(kind, level, ticks):
        """A platform of the biome of this kind alone, in the dark. What is born leaves within the turn."""
        s.setup(f"?difficulty {level}", f"time set {64 * 24000 + 18000}", f"?fillbiome -16 -60 -16 31 -56 31 field:{kind}",
                "gamemode creative alice", "tp alice 50.5 -50 8.5", "?setblock 50 -51 8 glass")
        alice.look(0, 0)
        s.step(10)
        s.rules(mob_spawning=True)
        s.setup("data modify storage field:log running set value 1b")
        found = []
        for _ in range(0, ticks, 400):
            s.step(400)
            found += rows()
        s.setup("data remove storage field:log running")
        s.rules(mob_spawning=False)
        field.clear(s)
        return traits(found)

    def caged(kind, level, pulses):
        s.setup(f"?difficulty {level}", f"time set {64 * 24000 + 18000}", "tp alice 4.5 -52 4.5", "?setblock 4 -53 4 glass",
                "?setblock 4 -60 4 air",
                f'setblock 4 -60 4 spawner{{SpawnData:{{entity:{{id:"minecraft:{kind}"}},custom_spawn_rules:'
                '{block_light_limit:[0,15],sky_light_limit:[0,15]}},Delay:0s,MinSpawnDelay:1s,MaxSpawnDelay:1s,'
                'SpawnCount:100s,SpawnRange:8s,RequiredPlayerRange:32s,MaxNearbyEntities:32767s}')
        s.setup("data modify storage field:log running set value 1b")
        found = []
        for _ in range(0, pulses, 20):
            s.step(20)
            found += rows()
        s.setup("data remove storage field:log running", "setblock 4 -60 4 air")
        field.clear(s)
        return traits(found)

    if places:
        for kind in NAMED:
            context.case(f"natural {kind} hard", lambda: natural(kind, "hard", 8000))
            context.case(f"caged {kind} hard", lambda: caged(kind, "hard", 200))
        context.case("caged strider normal", lambda: caged("strider", "normal", 100))
        return
    for kind in NAMED:
        for level, total in (("easy", 10000), ("normal", 10000), ("hard", 20000)):
            context.case(f"{kind} {level}", lambda: born(kind, level, total))
        context.case(f"{kind} hard on day 0", lambda: born(kind, "hard", 5000, 0))
    context.case("zombie normal beside chickens", lambda: born("zombie", "normal", 10000, before=(
        "summon chicken 4.5 -60 4.5", "summon chicken 12.5 -60 4.5", "summon chicken 4.5 -60 14.5")))
    for kind in ARMED:
        for level in ("easy", "normal", "hard"):
            context.case(f"{kind} {level}", lambda: born(kind, level, 4000))
    for kind in OTHERS:
        context.case(f"{kind} normal", lambda: born(kind, "normal", 10000 if kind == "strider" else 2000))
