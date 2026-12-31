# SPDX-License-Identifier: AGPL-3.0-only
"""The block's data before it is broken, and every stack that appears, with its components, in order."""
from probekit.stage import FLOOR, Stage


def run(context):
    server = context.server
    stage = Stage(context, "alice")
    alice = stage.players["alice"]
    server.setup("tick rate 100")
    snbt = context.version.form("text_component") == "snbt"
    enchanted = lambda item, name, level: f"{item}[enchantments=" + (f"{{{name}:{level}}}" if snbt else f'{{levels:{{"minecraft:{name}":{level}}}}}') + "]"
    name = context.version.fill("CustomName:${text:Named}")
    texture = 'profile:{name:"Someone",properties:[{name:"textures",value:"e30="}]}'
    blocks = {
        "enchanting table": "enchanting_table", "named enchanting table": f"enchanting_table{{{name}}}",
        "head": "player_head", "head with a profile": f'player_head{{{texture},note_block_sound:"minecraft:block.bell.use"}}',
        "wall head with a profile": f'player_wall_head[facing=north]{{{texture},note_block_sound:"minecraft:block.bell.use"}}',
        "named head": f"player_head{{custom_name:{context.version.fill('${text:Named}')}}}",
        "creeper head with a sound": 'creeper_head{note_block_sound:"minecraft:block.bell.use"}',
        "banner": "red_banner", "patterned banner": f'red_banner{{{name},patterns:[{{pattern:"minecraft:cross",color:"blue"}}]}}',
        "patterned wall banner": 'red_wall_banner[facing=north]{patterns:[{pattern:"minecraft:cross",color:"blue"}]}',
        "beacon": f"beacon{{{name}}}", "chest with things": f'chest{{{name},Items:[{{Slot:3b,id:"minecraft:apple",count:5}},{{Slot:0b,id:"minecraft:stick",count:2}}]}}',
        "locked chest": 'chest{lock:{items:"minecraft:stick"}}',
        "furnace with things": f'furnace{{{name},Items:[{{Slot:0b,id:"minecraft:cod",count:5}},{{Slot:2b,id:"minecraft:cooked_cod",count:2}}],RecipesUsed:{{"minecraft:cooked_cod":4}}}}',
        "shulker box with things": f'shulker_box{{{name},Items:[{{Slot:3b,id:"minecraft:apple",count:5}},{{Slot:0b,id:"minecraft:stick",count:2}}]}}',
        "empty shulker box": "red_shulker_box", "empty named shulker box": f"red_shulker_box{{{name}}}",
        "shulker box with a table": 'shulker_box{LootTable:"minecraft:chests/igloo_chest",LootTableSeed:5L}',
        "lectern with a book": 'lectern[has_book=true]{Book:{id:"minecraft:book",count:1}}',
        "jukebox with a disc": 'jukebox[has_record=true]{RecordItem:{id:"minecraft:music_disc_cat",count:1}}',
        "campfire with food": 'campfire{Items:[{Slot:1b,id:"minecraft:cod",count:1}]}',
        "chiseled bookshelf": 'chiseled_bookshelf[slot_1_occupied=true]{Items:[{Slot:1b,id:"minecraft:book",count:1}]}',
        "brewing stand": f'brewing_stand{{{name},Items:[{{Slot:3b,id:"minecraft:nether_wart",count:2}}],Fuel:3b}}',
        "hopper": f'hopper{{{name},Items:[{{Slot:1b,id:"minecraft:dirt",count:2}}]}}', "sign": "oak_sign{front_text:{messages:['\"a\"','\"\"','\"\"','\"\"']}}",
        "flower pot": "potted_poppy", "candles": "candle[candles=3]", "vault": "vault", "spawner": "spawner", "conduit": f"conduit{{{name}}}",
        "respawn anchor": "respawn_anchor[charges=2]", "suspicious sand": 'suspicious_sand{LootTable:"minecraft:archaeology/desert_well",LootTableSeed:5L}',
        "crafter": f'crafter{{{name},Items:[{{Slot:1b,id:"minecraft:dirt",count:2}}],disabled_slots:[I;4]}}',
        "daylight detector": "daylight_detector[inverted=true]", "turtle eggs": "turtle_egg[eggs=3]", "bed": "red_bed[part=head,facing=north]"}
    sherds = 'sherds:["minecraft:angler_pottery_sherd","minecraft:archer_pottery_sherd","minecraft:brick","minecraft:blade_pottery_sherd"]'
    blocks |= {"pot": "decorated_pot", "pot with sherds": f"decorated_pot{{{sherds}}}",
               "pot with sherds and bricks inside": f'decorated_pot{{{sherds},item:{{id:"minecraft:brick",count:3}}}}'}
    for kind in ("bee_nest", "beehive"):
        bee = '{entity_data:{id:"minecraft:bee"},ticks_in_hive:5,min_ticks_in_hive:600}'
        for honey in (0, 5):
            blocks[f"{kind} with honey {honey}"] = f"{kind}[honey_level={honey}]"
            blocks[f"{kind} with honey {honey} and a bee"] = f"{kind}[honey_level={honey}]{{bees:[{bee}]}}"
    tools = {"hand": "air", "pickaxe": "diamond_pickaxe", "silk touch": enchanted("diamond_pickaxe", "silk_touch", 1), "sword": "diamond_sword"}
    pots = ("pot", "pot with sherds", "pot with sherds and bricks inside")

    def scene(block):
        stage.clear((0, 0))
        stage.setup("effect give alice haste infinite 255 true", "effect give alice strength infinite 255 true")
        stage.setup(f"setblock 0 {FLOOR} 2 {block}")
        return [line.split("block data: ", 1)[-1] for line in server.ask(f"data get block 0 {FLOOR} 2")]

    def dig(block, tool, mode="survival"):
        before = scene(block)
        stage.setup(f"gamemode {mode} alice")
        stage.hold("alice", tool)
        server.step(1)
        alice.sequence += 1
        where = {"x": 0, "y": FLOOR, "z": 2}
        alice.send("block_dig", status=0, location=where, face=1, sequence=alice.sequence)
        for _ in range(60):   # those that a full haste does not break at once
            if "passed" in " ".join(server.ask(f"execute if block 0 {FLOOR} 2 air")):
                break
            alice.sequence += 1
            alice.send("block_dig", status=2, location=where, face=1, sequence=alice.sequence)
        return {"before": before, "stacks": stage.drops(), "gone": "passed" in " ".join(server.ask(f"execute if block 0 {FLOOR} 2 air")),
                "bees": server.ask("execute if entity @e[type=bee]")}

    for label, block in blocks.items():
        for tool, item in tools.items():
            if tool != "sword" or label in pots:
                context.case(f"{label}, {tool}", lambda: dig(block, item))
        context.case(f"{label}, creative", lambda: dig(block, "diamond_pickaxe", "creative"))

    def by_command(block, command, ticks=1):
        before = scene(block)
        stage.setup(command)
        server.step(ticks)
        return {"before": before, "stacks": stage.drops()}
    for label, block in blocks.items():
        context.case(f"{label}, setblock destroy", lambda: by_command(block, f"setblock 0 {FLOOR} 2 air destroy"))
        context.case(f"{label}, TNT", lambda: by_command(block, f"summon tnt 0.5 {FLOOR + 1} 2.5 {{fuse:1s}}", 2))
        context.case(f"{label}, loot mine", lambda: by_command(block, f"loot spawn 0 {FLOOR + 2} 0 mine 0 {FLOOR} 2 diamond_pickaxe"))
