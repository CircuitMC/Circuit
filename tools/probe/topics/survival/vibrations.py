# SPDX-License-Identifier: AGPL-3.0-only
"""One act of a player per fresh sculk sensor three blocks away, with the clock running.
The player stands on wool, which silences steps. The sensor is placed just before the act.
A second later it keeps the frequency of the last vibration it received (0 for none), and
a comparator beside it told its strength. Several acts send more than one event: the sensor
takes one in a tick and then rests, so the first loudest one stays.
"""
import time

from topics.survival.scene import Scene

SENSOR = "8 -60 7"


def run(context):
    s = Scene(context, witness=False)
    alice, version = s.alice, context.version
    s.setup("tick rate 20", "tick unfreeze")

    def scene(*commands, mode="survival"):
        s.setup("?gamemode survival alice", "?clear alice", "?effect clear alice", "?ride alice dismount",
                "?fill 3 -60 3 13 -51 13 air", "?fill 3 -61 3 13 -61 13 stone", "fill 7 -61 9 9 -61 11 white_wool",
                "?kill @e[type=!player]", f"gamemode {mode} alice", "tp alice 8.5 -60 10.5 180 30", *commands)
        alice.send("held_item_slot", slotId=0)
        alice.request(op="settle")
        time.sleep(.5)
        alice.rows()

    def heard(act, wait=1.2, tail=()):
        s.setup(f"?setblock {SENSOR} air", f"setblock {SENSOR} sculk_sensor")
        time.sleep(.3)
        act()
        alice.request(op="settle")
        time.sleep(wait)
        result = s.data(f"block {SENSOR} last_vibration_frequency")
        if tail:
            s.setup(*tail)
        return result

    def entity(kind, at="10.5 -60 9.5", tags=""):
        """Summons one entity and returns what the client calls it."""
        alice.rows()
        s.setup(f"summon {kind} {at} {{NoAI:1b{',' + tags if tags else ''}}}")
        time.sleep(.5)
        seen = [p["entityId"] for way, packet, p in alice.rows() if packet == "spawn_entity"]
        return seen[-1]

    def touch(target):
        alice.send("use_entity", target=target, mouse=0, hand=0, sneaking=False)

    def case(name, act, *commands, hold=None, mode="survival", wait=1.2):
        def body():
            scene(*commands, mode=mode)
            if hold:
                s.hold(hold)
                time.sleep(.2)
            return heard(act, wait)
        context.case(name, body)

    def on(x, y, z, face=1):
        return lambda: alice.use_on(x, y, z, face)

    def look_use(pitch=0, yaw=180):
        return lambda: alice.use(yaw, pitch)

    case("nothing", lambda: None)
    # blocks that open, switch and hold
    for block in ("lever[face=floor]", "stone_button[face=floor]", "oak_trapdoor", "oak_fence_gate", "oak_door", "chest", "barrel",
                  "ender_chest", "note_block", "repeater", "comparator", "daylight_detector", "cake", "bell[attachment=floor]",
                  "composter", "jukebox", "crafting_table", "decorated_pot", "shulker_box", "trapped_chest", "hopper"):
        case(f"use {block}", on(7, -60, 9), f"setblock 7 -60 9 {block}", hold="bread 3" if "pot" in block or "compost" in block else None)
    case("use open trapdoor", on(7, -60, 9), "setblock 7 -60 9 oak_trapdoor[open=true]")
    case("use lever on", on(7, -60, 9), "setblock 7 -60 9 lever[face=floor,powered=true]")
    case("close chest", lambda: alice.close(1), "setblock 7 -60 9 chest")
    # items on blocks
    for item, block in (("stone", "stone"), ("oak_door", "stone"), ("string 2", "stone"), ("flint_and_steel", "stone"), ("flint_and_steel", "tnt"),
                        ("water_bucket", "stone"), ("bone_meal", "grass_block"), ("iron_hoe", "dirt"), ("iron_shovel", "grass_block"),
                        ("iron_axe", "oak_log"), ("honeycomb", "copper_block"), ("iron_axe", "waxed_copper_block"), ("shears", "pumpkin"),
                        ("music_disc_cat", "jukebox"), ("ender_eye", "end_portal_frame"), ("glowstone", "respawn_anchor"),
                        ("glass_bottle", "water_cauldron[level=3]"), ("bucket", "water_cauldron[level=3]"), ("water_bucket", "cauldron"),
                        ("brush", "suspicious_sand"), ("armor_stand", "stone"), ("item_frame", "stone"), ("oak_boat", "stone"),
                        ("minecart", "rail"), ("firework_rocket", "stone"), ("cow_spawn_egg", "stone"), ("end_crystal", "obsidian"),
                        ("glow_ink_sac", "oak_sign"), ("candle", "stone"), ("flint_and_steel", "candle"), ("flint_and_steel", "campfire[lit=false]"),
                        ("iron_shovel", "campfire"), ("potion", "dirt"), ("compass", "lodestone"), ("lead", "oak_fence"),
                        ("book", "lectern"), ("writable_book", "lectern"), ("sea_pickle", "stone"), ("slime_ball", "stone")):
        def act(item=item, block=block):
            alice.use_on(7, -60, 9, 1)
            if item in ("oak_boat",):
                alice.use(135, 60)
        case(f"{item} on {block}", act, f"setblock 7 -60 9 {block}", hold=item)
    # The same away from the wool under the yard, which dampens what stands on it.
    for item, block in (("minecart", "rail"), ("oak_boat", "stone"), ("firework_rocket", "stone"), ("armor_stand", "stone")):
        def bare(item=item):
            alice.use_on(11, -60, 9, 1)
            if item == "oak_boat":
                alice.use(-90, 35)
        case(f"{item} on {block} over stone", bare, f"setblock 11 -60 9 {block}", hold=item)
    case("string between hooks", on(9, -61, 8), "setblock 6 -60 8 stone", "setblock 11 -60 8 stone", "setblock 7 -60 8 tripwire_hook[facing=east]",
         "setblock 10 -60 8 tripwire_hook[facing=west]", "setblock 8 -60 8 tripwire", hold="string")
    case("string broken", lambda: s.setup("setblock 8 -60 8 air destroy"), "setblock 6 -60 8 stone", "setblock 11 -60 8 stone",
         "setblock 7 -60 8 tripwire_hook[facing=east]", "setblock 10 -60 8 tripwire_hook[facing=west]",
         "fill 8 -60 8 9 -60 8 tripwire", "setblock 9 -60 8 air", "setblock 9 -60 8 tripwire")
    # items in the air
    for item, pitch, pause in (("ender_pearl", 60, 1.5), ("snowball", 60, 1.2), ("egg", 60, 1.2), ("splash_potion", 60, 1.2), ("wind_charge", 60, 1.2),
                               ("experience_bottle", 60, 1.2), ("fishing_rod", 60, 1.2), ("goat_horn[instrument=ponder_goat_horn]", 0, 1.2),
                               ("iron_helmet", 0, 1.2), ("elytra", 0, 1.2), ("apple", 0, 3.), ("honey_bottle", 0, 3.5), ("potion", 0, 3.),
                               ("milk_bucket", 0, 3.), ("shield", 0, 1.2), ("spyglass", 0, 1.2), ("ender_eye", 0, 1.2), ("writable_book", 0, 1.2),
                               ("map", 0, 1.2), ("knowledge_book", 0, 1.2), ("bundle", 0, 1.2)):
        case(f"use {item.split('[')[0]}", look_use(pitch), hold=item, wait=pause, *(["effect give alice hunger 2 255"] if item == "apple" else []))

    def shot(item, charge):
        def act():
            alice.use(180, 60)
            time.sleep(charge)
            alice.sequence += 1
            alice.send("block_dig", status=5, location=dict(x=0, y=0, z=0), face=0, sequence=alice.sequence)
        return act
    case("bow", shot("bow", 1.2), "item replace entity alice container.9 with arrow 4", hold="bow")
    case("trident", shot("trident", .8), hold="trident")
    case("crossbow loaded", shot("crossbow", 1.6), "item replace entity alice container.9 with arrow 4", hold="crossbow")
    case("crossbow fired", look_use(60), hold='crossbow[charged_projectiles=[{id:"minecraft:arrow",count:1}]]')

    # worn things: put on by swapping in the inventory, taken off again
    def worn(fill, button, slot):
        return lambda: alice.click(0, slot, button, 2)
    case("equip by key", worn(True, 0, 5), hold="iron_helmet")
    case("unequip by key", worn(False, 0, 5), "item replace entity alice armor.head with iron_helmet")
    case("offhand swap", lambda: alice.send("block_dig", status=6, location=dict(x=0, y=0, z=0), face=0, sequence=0), hold="iron_sword")
    case("select shield", lambda: alice.send("held_item_slot", slotId=1), "item replace entity alice hotbar.1 with iron_sword")
    case("equipped by command", lambda: s.setup("item replace entity alice armor.chest with iron_chestplate"))
    case("unequipped by command", lambda: s.setup("item replace entity alice armor.chest with air"),
         "item replace entity alice armor.chest with iron_chestplate")
    case("drop an item", lambda: alice.send("block_dig", status=4, location=dict(x=0, y=0, z=0), face=0, sequence=0), hold="stone")

    # entities
    def on_entity(name, kind, item=None, tags="", at="10.5 -60 9.5", mouse=0, wait=1.2):
        def body():
            # Nobody survives a creeper or a crystal otherwise, and in water it breaks no sensor.
            scene(*(["effect give alice resistance 60 4 true", "fill 9 -60 8 11 -60 10 glass", "setblock 10 -60 9 water"]
                    if kind == "end_crystal" else ["effect give alice resistance 60 4 true"] if kind == "creeper" else []))
            target = entity(kind, at, tags)
            if item:
                s.hold(item)
                time.sleep(.2)
            return heard(lambda: alice.send("use_entity", target=target, mouse=mouse, **({"hand": 0} if mouse == 0 else {}), sneaking=False), wait)
        context.case(name, body)
    saddle = "Saddle:1b" if str(version) == "1.21.4" else 'equipment:{saddle:{id:"minecraft:saddle",count:1}}'
    on_entity("mount a minecart", "minecart")
    on_entity("mount a boat", "oak_boat")
    on_entity("mount a pig", "pig", tags=saddle)
    on_entity("saddle a pig", "pig", "saddle")
    on_entity("shear a sheep", "sheep", "shears")
    on_entity("dye a sheep", "sheep", "red_dye")
    on_entity("milk a cow", "cow", "bucket")
    on_entity("feed a cow", "cow", "wheat")
    on_entity("name a cow", "cow", 'name_tag[custom_name="\\"Ann\\""]' if str(version) == "1.21.4" else 'name_tag[custom_name="Ann"]')
    on_entity("leash a cow", "cow", "lead")
    on_entity("shear a snow golem", "snow_golem", "shears")
    on_entity("shear a mooshroom", "mooshroom", "shears")
    on_entity("trade with a villager", "villager", tags='VillagerData:{profession:"minecraft:farmer",level:2,type:"minecraft:plains"}')
    on_entity("sit a wolf", "wolf", tags="Tame:1b")
    on_entity("light a creeper", "creeper", "flint_and_steel", wait=.8)
    on_entity("collect an axolotl", "axolotl", "water_bucket")
    on_entity("repair an iron golem", "iron_golem", "iron_ingot", tags="Health:50f")
    on_entity("put on an armor stand", "armor_stand", "iron_helmet")
    on_entity("turn an item frame", "item_frame", "stone", at="7 -60 9", tags="Facing:1b")
    on_entity("hit a cow", "cow", mouse=1)
    on_entity("kill a chicken", "chicken", "iron_sword", mouse=1)
    on_entity("hit an armor stand", "armor_stand", mouse=1)
    on_entity("hit a minecart", "minecart", mouse=1)
    on_entity("hit a boat", "oak_boat", mouse=1)
    on_entity("hit a crystal", "end_crystal", mouse=1)

    def leave():
        scene("summon minecart 10.5 -60 9.5", "ride alice mount @e[type=minecart,limit=1]")

        def act():
            alice.sneak(True)
            if version.form("sneaking") != "player_input":
                alice.send("player_input", inputs={"shift": True})
            time.sleep(.3)
            alice.sneak(False)
        return heard(act)
    context.case("dismount a minecart", leave)

    # commands and the world
    for name, commands in (
            ("fall on stone", ["tp alice 8.5 -57 7.5"]), ("lightning", ["summon lightning_bolt 11.5 -60 9.5"]),
            ("explosion", ["summon tnt 12.5 -60 12.5 {fuse:1}"]), ("teleport", ["tp alice 8.5 -60 10.5"]),
            ("damage", ["damage alice 1"]), ("cow dies", ["kill @e[type=cow]"]), ("setblock", ["setblock 7 -60 9 stone"]),
            ("setblock destroy", ["setblock 9 -60 9 air destroy"]), ("gamemode", ["gamemode creative alice"]),
            ("arrow lands", ["summon arrow 10.5 -58 9.5"]), ("item lands", ['summon item 10.5 -58 9.5 {Item:{id:"minecraft:stone",count:1}}']),
            ("redstone door", ["setblock 9 -60 10 redstone_block"]), ("piston", ["setblock 6 -60 9 redstone_block"]),
            ("dispenser", ["setblock 12 -60 9 redstone_block"])):
        extra = {"explosion": ["effect give alice resistance 60 4 true"], "cow dies": ["summon cow 10.5 -60 9.5 {NoAI:1b}"], "setblock destroy": ["setblock 9 -60 9 stone"],
                 "redstone door": ["setblock 9 -60 9 iron_door[half=lower]", "setblock 9 -59 9 iron_door[half=upper]"],
                 "piston": ["setblock 7 -60 9 piston[facing=up]"],
                 "dispenser": ['setblock 11 -60 9 dispenser[facing=west]{Items:[{Slot:0b,id:"minecraft:arrow",count:1}]}']}.get(name, [])
        case(name, lambda commands=commands: s.setup(*commands), *extra)

    def glide():
        scene("item replace entity alice armor.chest with elytra", "effect give alice slow_falling 60 0 true", "tp alice 8.5 -56 10.5 180 0")
        return heard(lambda: alice.send("entity_action", entityId=alice.entity, actionId="start_fall_flying", jumpBoost=0), 2.)
    context.case("glide", glide)
