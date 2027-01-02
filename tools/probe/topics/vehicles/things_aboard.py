# SPDX-License-Identifier: AGPL-3.0-only
"""Bodies with a fixed cell, and bodies that no tick moves, as riders and as carriers.

Every pair stands on its own spot. "summoned" gives the rider in the carrier's data, "ridden" uses /ride, "moved" teleports the
rider before it mounts. `rows` is the saved data of all bodies at the first reads, after the carrier was
moved by 2.25 blocks, and after the world was closed and opened. The walls that hang something stay as they are.
"""
from probekit.scene import entities, restart

HUNG = ("painting", "item_frame", "glow_item_frame", "leash_knot")
SHOWN = ("text_display", "item_display", "block_display", "interaction", "marker", "end_crystal")
OTHER = ("shulker", "evoker_fangs", "eye_of_ender", "experience_orb", "falling_block", "tnt", "arrow", "item", "area_effect_cloud",
         "ender_pearl", "fireball", "armor_stand", "lightning_bolt", "firework_rocket", "experience_bottle", "trident",
         "shulker_bullet", "llama_spit", "wind_charge", "ominous_item_spawner", "fishing_bobber", "minecart", "oak_boat")
KEYS = ("id", "Pos", "Motion", "Rotation", "OnGround", "block_pos", "TileX", "TileY", "TileZ", "Facing", "facing", "fall_distance", "FallDistance", "Tags", "AttachFace")
MORE = {"item": 'Item:{id:"minecraft:stick",count:1}', "experience_orb": "Value:3s", "falling_block": 'BlockState:{Name:"minecraft:sand"}',
        "ominous_item_spawner": 'item:{id:"minecraft:stick",count:1},spawn_item_after_ticks:100L', "item_frame": "Facing:3b", "glow_item_frame": "Facing:3b"}


def tree(entity):
    return {**{key: entity[key] for key in KEYS if key in entity},
            **({"Passengers": [tree(one) for one in entity["Passengers"]]} if entity.get("Passengers") else {})}


def run(context):
    s = context.server
    s.patient = True
    alice = s.join("alice")
    s.setup("gamemode creative alice", "tp alice 60.5 -60 60.5")

    def clear():
        for _ in range(2):
            s.setup("?kill @e[type=!player]")
            s.step(21)

    def place(i):
        return -28 + 8 * (i % 10), -28 + 8 * (i // 10)

    def read():
        rows = entities(s.ask("execute as @e[type=!player] run data get entity @s"))
        below = {tuple(one["UUID"]) for row in rows for one in row.get("Passengers", [])}
        return sorted((tree(row) for row in rows if tuple(row["UUID"]) not in below), key=lambda row: (row.get("Tags") or ["?"])[0])

    def follow(before=None):
        frames = {"at once": read()}
        for ticks in (1, 4, 100):
            s.step(ticks)
            frames[f"after {ticks}"] = read()
        s.setup("?execute as @e[tag=low] at @s run tp @s ~2.25 ~ ~")
        s.step(1)
        frames["moved"] = read()
        restart(s)
        s.step(1)
        frames["reopened"] = read()
        s.step(110)
        frames["later"] = read()
        return frames

    def summoned(names, carrier="pig"):
        clear()
        refused = {}
        for i, name in enumerate(names):
            x, z = place(i)
            more = f",{MORE[name]}" if name in MORE else ""
            refused[name] = s.ask(f'summon {carrier} {x}.5 -60 {z}.5 {{NoAI:1b,Silent:1b,Tags:["{name}",low],Passengers:[{{id:"minecraft:{name}",Tags:[top]{more}}}]}}')
        return {"answers": refused, "frames": follow()}

    def ridden(names, moved):
        clear()
        answers = {}
        for i, name in enumerate(names):
            x, z = place(i)
            more = f",{MORE[name]}" if name in MORE else ""
            s.setup(f'summon pig {x}.5 -60 {z}.5 {{NoAI:1b,Silent:1b,Tags:["{name}",low]}}', f"fill {x + 2} -60 {z + 2} {x + 2} -59 {z + 2} {'oak_fence' if name == 'leash_knot' else 'stone'}")
            z2 = z + (2 if name == "leash_knot" else 3)
            answers[name] = [s.ask(f'summon {name} {x + 2} -59 {z2} {{Tags:["top{i}",top]{more}}}')]
        s.step(1)
        if moved:
            for i, name in enumerate(names):
                answers[name].append(s.ask(f"execute as @e[tag=top{i}] at @s run tp @s ~1 ~ ~0.25"))
            s.step(1)
        for i, name in enumerate(names):
            answers[name].append(s.ask(f"ride @e[tag=top{i},limit=1] mount @e[tag={name},limit=1]"))
        frames = follow()
        answers["leave"] = [s.ask(f"ride @e[tag=top{i},limit=1] dismount") for i in range(len(names))]
        s.step(1)
        frames["left"] = read()
        return {"answers": answers, "frames": frames}

    def under(names):
        clear()
        answers = {}
        for i, name in enumerate(names):
            x, z = place(i)
            more = f",{MORE[name]}" if name in MORE else ""
            s.setup(f"fill {x + 2} -60 {z + 2} {x + 2} -59 {z + 2} {'oak_fence' if name == 'leash_knot' else 'stone'}")
            z2 = z + (2 if name == "leash_knot" else 3)
            answers[name] = s.ask(f'summon {name} {x + 2} -59 {z2} {{Tags:["{name}"]{more},Passengers:[{{id:"minecraft:chicken",NoAI:1b,Tags:[top]}}]}}')
        return {"answers": answers, "frames": follow()}

    context.case("hung, summoned aboard", lambda: summoned(HUNG))
    context.case("hung, summoned aboard a cart", lambda: summoned(HUNG, "minecart"))
    context.case("hung, ride", lambda: ridden(HUNG, False))
    context.case("hung, moved and ride", lambda: ridden(HUNG, True))
    context.case("hung as carriers", lambda: under(HUNG))
    context.case("shown, summoned aboard", lambda: summoned(SHOWN))
    context.case("shown, ride", lambda: ridden(SHOWN, False))
    context.case("shown, moved and ride", lambda: ridden(SHOWN, True))
    context.case("other, summoned aboard", lambda: summoned(OTHER))
    context.case("other, moved and ride", lambda: ridden(OTHER, True))

    def grounded():
        clear()
        answers = [s.ask(f'summon armor_stand {4 * i}.5 -60 0.5 {{Tags:["{name}"],Passengers:[{{id:"minecraft:{name}",OnGround:1b}}]}}') for i, name in enumerate(SHOWN)]
        return {"answers": answers, "frames": follow()}
    context.case("shown, summoned aboard with the ground flag", grounded)
