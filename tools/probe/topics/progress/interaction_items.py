# SPDX-License-Identifier: AGPL-3.0-only
"""One right click, or a second one as well, on a creature that does not think. `item`: the event carried a stack, and its
count then; `held`: what is left in the hand."""
from probekit.stage import FLOOR, Stage, trackers

FOOD = {"cow": "wheat", "pig": "carrot", "chicken": "wheat_seeds", "sheep": "wheat", "rabbit": "carrot", "frog": "slime_ball", "turtle": "seagrass",
        "axolotl": "tropical_fish_bucket", "bee": "poppy", "fox": "sweet_berries", "goat": "wheat", "hoglin": "crimson_fungus", "panda": "bamboo",
        "strider": "warped_fungus", "camel": "cactus", "sniffer": "torchflower_seeds", "armadillo": "spider_eye", "mooshroom": "wheat", "ocelot": "cod",
        "horse": "golden_carrot", "llama": "hay_block", "tadpole": "slime_ball"}
SINGLE = ("saddle", "iron_horse_armor", "wolf_armor", "shears", "flint_and_steel", "brush", "iron_helmet", "white_harness")
OWNED = 'Owner:[I;$owner],Tame:1b'


def prepare(context):
    context.server.pack("stage", trackers(
        interacted=("player_interacted_with_entity", {}),
        interacted_with=("player_interacted_with_entity", {"item": {"count": {"min": 1}}}),
        interacted_with_all=("player_interacted_with_entity", {"item": {"count": 4}}),
        interacted_with_fewer=("player_interacted_with_entity", {"item": {"count": {"min": 1, "max": 3}}}),
        **({"sheared": ("player_sheared_equipment", {})} if context.version.can("sheared_equipment_trigger") else {}), tamed=("tame_animal", {}), rode=("started_riding", {}), traded=("villager_trade", {}),
        filled=("filled_bucket", {}), summoned=("summoned_entity", {}), cured=("cured_zombie_villager", {}), consumed=("consume_item", {})))


def run(context):
    server = context.server
    stage = Stage(context, "alice")
    server.setup("time set midnight", "tick rate 100")
    owner = ",".join(map(str, stage.uuid("alice")))
    still = "NoAI:1b,NoGravity:1b,Silent:1b"

    def click(kind, item="air", data="", clicks=1, count=4, sneak=False, offhand=False):
        stage.clear((0, 0), height=9)
        other = stage.summon(kind, 0.5, FLOOR, 2.2, still + ("," + data.replace("$owner", owner) if data else ""))
        if item in SINGLE:
            count = 1
        if item != "air":
            stage.hold("alice", f"{item} {count}", "weapon.offhand" if offhand else "weapon.mainhand")
        server.step(2)
        stage.id(other)
        stage.events()
        result = []
        if sneak:
            stage.players["alice"].sneak(True)
        for _ in range(clicks):
            stage.interact("alice", other, 1 if offhand else 0)
            now = stage.events()
            result.append({"events": [name for name, *_ in now["events"]], "held": stage.held("alice"), **({"awards": now["awards"]} if now["awards"] else {})})
        if sneak:
            stage.players["alice"].sneak(False)
        return result

    kinds = set(stage.kinds.values())
    for kind, food in FOOD.items():
        context.case(f"feed {kind}", lambda: click(kind, food, count=1 if "bucket" in food else 4, clicks=2))
        context.case(f"feed young {kind}", lambda: click(kind, food, "Age:-24000" if kind != "tadpole" else "Age:0", count=1 if "bucket" in food else 4))
    for kind in ("cow", "wolf", "cat", "frog", "horse", "iron_golem", "villager", "zombie", "creeper", "oak_boat", "minecart"):
        context.case(f"empty hand on {kind}", lambda: click(kind))
        context.case(f"stick on {kind}", lambda: click(kind, "stick"))
        context.case(f"lead on {kind}", lambda: click(kind, "lead", clicks=2))
        context.case(f"one lead on {kind}", lambda: click(kind, "lead", clicks=2, count=1))
        context.case(f"name tag on {kind}", lambda: click(kind, "name_tag[custom_name=" + stage.text({"text": "Name"}) + "]"))
        context.case(f"plain name tag on {kind}", lambda: click(kind, "name_tag"))
    tame = {"wolf": ("bone", "beef", "red_dye", "wolf_armor", "armadillo_scute", "cooked_beef"), "cat": ("cod", "red_dye"), "parrot": ("wheat_seeds", "cookie")}
    for kind, items in tame.items():
        for item in items:
            context.case(f"{item} on wild {kind}", lambda: click(kind, item))
            context.case(f"{item} on own {kind}", lambda: click(kind, item, OWNED))
            context.case(f"{item} on own hurt {kind}", lambda: click(kind, item, OWNED + ",Health:2f"))
        context.case(f"empty hand on own {kind}", lambda: click(kind, "air", OWNED, clicks=2))
    for data in ("", "Tame:1b"):
        state = "tame" if data else "wild"
        for kind in ("horse", "donkey", "llama", "skeleton_horse"):
            for item in ("air", "saddle", "iron_horse_armor", "chest", "red_carpet", "wheat", "golden_apple", "apple"):
                context.case(f"{item} on {state} {kind}", lambda: click(kind, item, data))
        context.case(f"sneak at {state} horse", lambda: click("horse", "air", data, sneak=True))
    form = (lambda slot, item, damage: f'equipment:{{{slot}:{{id:"minecraft:{item}",count:1,components:{{"minecraft:damage":{damage}}}}}}}') \
        if context.version.can("equipment_field") else (lambda slot, item, damage: f'body_armor_item:{{id:"minecraft:{item}",count:1,components:{{"minecraft:damage":{damage}}}}}')
    for damage in (0, 4, 12):
        context.case(f"scute on wolf armor with damage {damage}", lambda: click("wolf", "armadillo_scute", OWNED + "," + form("body", "wolf_armor", damage)))
        context.case(f"shears on wolf armor with damage {damage}", lambda: click("wolf", "shears", OWNED + "," + form("body", "wolf_armor", damage), count=1))
    for kind, item, data in (
            ("cow", "bucket", ""), ("goat", "bucket", ""), ("mooshroom", "bowl", ""), ("mooshroom", "bucket", ""), ("mooshroom", "shears", ""), ("mooshroom", "poppy", 'Type:"brown"'),
            ("sheep", "shears", ""), ("sheep", "shears", "Sheared:1b"), ("sheep", "red_dye", ""), ("sheep", "white_dye", ""), ("snow_golem", "shears", ""),
            ("bogged", "shears", ""), ("pig", "saddle", ""), ("strider", "saddle", ""), ("pig", "air", ""), ("camel", "air", ""), ("camel", "saddle", ""),
            ("allay", "stick", ""), ("allay", "amethyst_shard", ""), ("cod", "water_bucket", ""), ("axolotl", "water_bucket", ""), ("tadpole", "water_bucket", ""),
            ("iron_golem", "iron_ingot", "Health:50f"), ("iron_golem", "iron_ingot", ""), ("creeper", "flint_and_steel", ""), ("creeper", "fire_charge", ""),
            ("piglin", "gold_ingot", "IsImmuneToZombification:1b"), ("piglin", "golden_carrot", "IsImmuneToZombification:1b"), ("piglin", "gold_ingot", "IsImmuneToZombification:1b,IsBaby:1b"),
            ("zombie_villager", "golden_apple", ""), ("zombie_villager", "golden_apple", 'active_effects:[{id:"minecraft:weakness",duration:900}]'),
            ("villager", "emerald", 'VillagerData:{profession:"minecraft:farmer",level:1,type:"minecraft:plains"}'), ("villager", "air", 'VillagerData:{profession:"minecraft:farmer",level:1,type:"minecraft:plains"}'),
            ("villager", "bread", ""), ("villager", "emerald", "Age:-24000"), ("villager", "emerald", 'VillagerData:{profession:"minecraft:nitwit",level:1,type:"minecraft:plains"}'),
            ("wandering_trader", "emerald", ""), ("villager", "villager_spawn_egg", ""), ("cow", "cow_spawn_egg", ""), ("cow", "pig_spawn_egg", ""),
            ("dolphin", "cod", ""), ("armadillo", "brush", ""), ("panda", "bamboo", "Age:-24000"), ("trader_llama", "wheat", ""), ("cow", "carrot", ""), ("cow", "wheat", "Age:6000"),
            ("cow", "wheat", "InLove:600"), ("oak_chest_boat", "air", ""), ("minecart", "air", ""), ("chest_minecart", "air", ""), ("hopper_minecart", "air", ""),
            ("furnace_minecart", "coal", ""), ("furnace_minecart", "stick", ""), ("tnt_minecart", "flint_and_steel", ""), ("tnt_minecart", "air", ""),
            ("item_frame", "stick", "Facing:3b"), ("item_frame", "air", 'Facing:3b,Item:{id:"minecraft:stick",count:1}'), ("glow_item_frame", "stick", "Facing:3b"),
            ("armor_stand", "iron_helmet", ""), ("armor_stand", "air", ""), ("armor_stand", "stick", "ShowArms:1b"), ("leash_knot", "air", ""), ("interaction", "stick", "width:1f,height:1f,response:1b"),
            ("interaction", "stick", "width:1f,height:1f"), ("end_crystal", "stick", ""), ("experience_orb", "stick", ""), ("squid", "bucket", ""), ("happy_ghast", "white_harness", ""),
            ("happy_ghast", "snowball", ""), ("ghastling", "snowball", "")):
        if kind in kinds:
            context.case(f"{item} on {kind}" + (f" {{{data}}}" if data else ""), lambda: click(kind, item, data, count=1 if item.endswith("_bucket") else 4))
    context.case("wheat in the other hand on cow", lambda: click("cow", "wheat", offhand=True))
    context.case("boarding a cart twice", lambda: click("minecart", clicks=2))
