# SPDX-License-Identifier: AGPL-3.0-only
"""What the client is told after `request_stats`, before and after one act.

A case names what grew and by how much. Counters of time are left out where the scene is not about them.
"""
import re

from probekit.stage import FLOOR, Stage

CLOCKS = ("play_time", "total_world_time", "time_since_death", "time_since_rest", "crouch_time")


def run(context):
    server = context.server
    stage = Stage(context, "alice", "bob")
    alice = stage.players["alice"]
    snbt = context.version.form("text_component") == "snbt"
    tables = {"custom": context.reports.names("custom_stat"), **{kind: context.reports.names("item") for kind in ("crafted", "used", "broken", "picked_up", "dropped")},
              "mined": context.reports.names("block"), "killed": context.reports.names("entity_type"), "killed_by": context.reports.names("entity_type")}
    kinds = context.reports.names("stat_type")

    def counters(name="alice"):
        """Two requests in a row: the second brings what changed since the first, so both are added up."""
        client = stage.players[name]
        client.rows()
        client.send("client_command", actionId="request_stats")
        told = [params["entries"] for kind, packet, params in client.rows() if kind == "rx" and packet == "statistics"]
        for entries in told:
            for entry in entries:
                kind = kinds[entry["categoryId"]]
                known[name][f"{kind}/{tables[kind][entry['statisticId']]}"] = entry["value"]
        return dict(known[name])
    known = {"alice": {}, "bob": {}}

    def measure(act, prepare=(), clocks=False, name="alice", place=(0, 0)):
        stage.clear(place, (-6, -6))
        stage.setup(*prepare)
        server.step(2)
        before = counters(name)
        more = act()
        after = counters(name)
        grown = {key: value - before.get(key, 0) for key, value in sorted(after.items())
                 if value != before.get(key, 0) and (clocks or key.removeprefix("custom/") not in CLOCKS)}
        return {"grew": grown, **(more or {})}

    # Digging.
    def dig(block, tool, blocks=1):
        def act():
            for number in range(blocks):
                stage.setup(f"setblock 0 {FLOOR} 2 {block}")
                server.step(1)
                for status in (0, 2):
                    alice.sequence += 1
                    alice.send("block_dig", status=status, location={"x": 0, "y": FLOOR, "z": 2}, face=1, sequence=alice.sequence)
                    server.step(1 if status else 240)
                server.step(1)
            return {"left": "gone" if "Test passed" in " ".join(server.ask(f"execute if block 0 {FLOOR} 2 air")) else "stands", "held": stage.held("alice")}
        return measure(act, [f"item replace entity alice weapon.mainhand with {tool}"])
    for block, tool in (("stone", "iron_pickaxe"), ("stone", "stick"), ("stone", "air"), ("dirt", "air"), ("short_grass", "air"), ("short_grass", "shears"), ("diamond_ore", "wooden_pickaxe"),
                        ("oak_leaves", "shears"), ("chest", "air"), ("cobweb", "iron_sword"), ("stone", "iron_pickaxe[damage=249]"), ("torch", "iron_pickaxe"), ("stone", "iron_sword")):
        context.case(f"dig {block} with {tool}", lambda: dig(block, tool))
    context.case("dig stone in creative", lambda: measure(lambda: (alice.send("block_dig", status=0, location={"x": 0, "y": FLOOR, "z": 2}, face=1, sequence=0), server.step(2))[1],
                                                         ["gamemode creative alice", f"setblock 0 {FLOOR} 2 stone"]))

    # Windows.
    def window(block):
        alice.use_on(0, FLOOR, 2, face=2)
        opened = [params["windowId"] for kind, packet, params in alice.rows() if kind == "rx" and packet == "open_window"]
        return opened[-1] if opened else None

    def craft(block, stacks, clicks, first, extra=()):
        """`stacks` lie in the hotbar, whose window slots begin at `first`; `clicks` are (slot, button, mode)."""
        def act():
            number = window(block)
            for slot, button, mode in clicks:
                alice.click(number, slot, button, mode)
            alice.rows()
            if number is not None:
                alice.close(number)
            server.step(2)
        return measure(act, [f"setblock 0 {FLOOR} 2 {block}", *extra, *(f"item replace entity alice hotbar.{number} with {stack}" for number, stack in enumerate(stacks))])
    planks = [(37, 0, 0), (2, 1, 0), (5, 1, 0), (37, 0, 0)]
    context.case("craft sticks once", lambda: craft("crafting_table", ["oak_planks 2"], [*planks, (0, 0, 0), (39, 0, 0)], 37))
    context.case("craft sticks with a full row at once", lambda: craft("crafting_table", ["oak_planks 8"], [(37, 0, 0), (2, 1, 0), (5, 1, 0), (2, 1, 0), (5, 1, 0), (2, 1, 0), (5, 1, 0), (37, 0, 0), (0, 0, 1)], 37))
    context.case("throw a crafted stack", lambda: craft("crafting_table", ["oak_planks 2"], [*planks, (0, 0, 4)], 37))
    context.case("craft to a hotbar slot", lambda: craft("crafting_table", ["oak_planks 2"], [*planks, (0, 5, 2)], 37))
    context.case("open a table and close it", lambda: craft("crafting_table", [], [], 37))
    for name, block in (("take from a furnace", "furnace"), ("take from a smoker", "smoker"), ("take from a blast furnace", "blast_furnace")):
        filled = f'{block}{{Items:[{{Slot:2b,id:"minecraft:iron_ingot",count:5}}]}}'
        context.case(f"{name} a stack at once", lambda: craft(filled, [], [(2, 0, 1)], 30))
        context.case(f"{name} half a stack", lambda: craft(filled, [], [(2, 1, 0), (30, 0, 0)], 30))
    for block in ("stonecutter", "smithing_table", "loom", "cartography_table", "grindstone", "anvil", "enchanting_table", "brewing_stand", "hopper", "dispenser", "dropper", "chest", "barrel",
                  "ender_chest", "trapped_chest", "shulker_box", "beacon", "lectern", "note_block", "jukebox", "cake", "bell", "crafter", "flower_pot", "cauldron", "water_cauldron[level=3]", "lever", "oak_door"):
        context.case(f"use {block}", lambda: craft(block, [], [], 37))

    # Things on the ground.
    def drop(status):
        alice.send("block_dig", status=status, location={"x": 0, "y": 0, "z": 0}, face=0, sequence=0)
        server.step(60)
        return {"held": stage.held("alice")}
    context.case("drop one", lambda: measure(lambda: drop(4), ["item replace entity alice weapon.mainhand with stone 5"]))
    context.case("drop a stack", lambda: measure(lambda: drop(3), ["item replace entity alice weapon.mainhand with stone 5"]))
    context.case("drop nothing", lambda: measure(lambda: drop(4)))

    def pick(full):
        stage.setup(f'summon item 0.5 {FLOOR} 0.5 {{Item:{{id:"minecraft:stone",count:10}}}}')
        server.step(20)
    context.case("pick up ten", lambda: measure(lambda: pick(False)))
    context.case("pick up part of ten", lambda: measure(lambda: pick(True), [f"item replace entity alice container.{number} with {'stone 60' if number == 9 else 'dirt 64'}" for number in range(36)]))
    context.case("give and take by command", lambda: measure(lambda: stage.setup("give alice stone 3", "clear alice stone")))

    # The hand.
    def use(item, ticks=5, release=None, yaw=0, pitch=0, prepare=(), slot="weapon.mainhand", hand=0):
        def act():
            alice.use(yaw, pitch, hand)
            server.step(ticks)
            if release is not None:
                alice.send("block_dig", status=5, location={"x": 0, "y": 0, "z": 0}, face=0, sequence=0)
                server.step(release)
            return {"held": stage.held("alice")}
        return measure(act, [f"item replace entity alice {slot} with {item}", *prepare])
    for item, ticks, release in (("bread 2", 40, None), ("bread 2", 10, 5), ("potion", 40, None), ("milk_bucket", 40, None), ("snowball 2", 5, None), ("egg 2", 5, None), ("ender_pearl 2", 40, None),
                                 ("experience_bottle 2", 30, None), ("fishing_rod", 5, None), ("bow", 25, 5), ("trident", 25, 5), ("crossbow", 40, 5), ("goat_horn", 5, None), ("spyglass", 5, 5), ("map 2", 5, None),
                                 ("written_book[written_book_content={title:\"t\",author:\"a\",pages:[]}]", 5, None), ("iron_helmet", 5, None), ("shield", 5, 5), ("water_bucket", 5, None), ("bucket", 5, None),
                                 ("firework_rocket 2", 5, None), ("wind_charge 2", 5, None), ("splash_potion", 5, None), ("ender_eye 2", 5, None), ("bundle", 5, None)):
        arrows = ["item replace entity alice inventory.0 with arrow 3"] if item in ("bow", "crossbow") else []
        context.case(f"use {item.split('[')[0]} for {ticks} ticks", lambda: use(item, ticks, release, prepare=arrows))
    context.case("the last bread", lambda: use("bread", 40))
    context.case("the last map of a creative player", lambda: use("map", 5, prepare=["gamemode creative alice"]))
    for item, block in (("dirt 3", "stone"), ("bone_meal 3", "wheat"), ("flint_and_steel", "stone"), ("flint_and_steel[damage=63]", "stone"), ("iron_hoe", "dirt"), ("iron_shovel", "grass_block"), ("iron_axe", "oak_log"),
                        ("shears", "pumpkin"), ("wheat_seeds 3", "farmland"), ("music_disc_cat", "jukebox"), ("glow_ink_sac 2", "oak_sign"), ("honeycomb 2", "copper_block"), ("glass_bottle 2", "water_cauldron[level=3]"),
                        ("oak_boat", "stone"), ("cow_spawn_egg 2", "stone"), ("armor_stand 2", "stone"), ("item_frame 2", "stone"), ("painting 2", "stone"), ("bucket", "water"), ("poppy 2", "flower_pot"), ("brush", "suspicious_sand")):
        def on(item=item, block=block):
            def act():
                if item == "bucket":
                    alice.use(0, 40)
                alice.use_on(0, FLOOR, 2, face=1 if block not in ("oak_sign", "pumpkin") else 2)
                server.step(5)
                return {"held": stage.held("alice")}
            return measure(act, [f"setblock 0 {FLOOR} 2 {block}", f"item replace entity alice weapon.mainhand with {item}"])
        context.case(f"use {item} on {block}", on)

    # Creatures.
    def meet(kind, item, data="", act="use", times=1, ticks=2):
        def run_():
            who = stage.summon(kind, 0.5, FLOOR, 2, "NoAI:1b,Silent:1b" + ("," + data if data else ""))
            server.step(2)
            for _ in range(times):
                stage.interact("alice", who) if act == "use" else stage.attack("alice", who)
                server.step(ticks)
            return {"held": stage.held("alice")}
        return measure(run_, [f"item replace entity alice weapon.mainhand with {item}"])
    for kind, item, data in (("sheep", "shears", ""), ("sheep", "shears[damage=237]", ""), ("sheep", "red_dye 2", ""), ("cow", "bucket", ""), ("cow", "wheat 3", ""), ("cow", "name_tag[custom_name=\"'x'\"]" if not snbt else "name_tag[custom_name=x]", ""),
                             ("cow", "lead 2", ""), ("pig", "saddle", ""), ("villager", "air", ""), ("villager", "air", 'VillagerData:{profession:"minecraft:farmer",level:1,type:"minecraft:plains"}'), ("iron_golem", "iron_ingot 2", "Health:20f"),
                             ("creeper", "flint_and_steel", ""), ("mooshroom", "bowl 2", "")):
        context.case(f"use {item.split('[')[0]}{' nearly broken' if 'damage' in item else ''} on {kind}{' with a job' if data.startswith('VillagerData') else ''}", lambda: meet(kind, item, data))
    for item in ("air", "iron_sword", "iron_sword[damage=249]", "iron_axe", "iron_pickaxe", "stick", "trident", "mace"):
        context.case(f"hit a cow with {item}", lambda: meet("cow", item, act="hit", ticks=15))
        context.case(f"kill a chicken with {item}", lambda: meet("chicken", item, "Health:.5f", act="hit", ticks=15))
    context.case("hit a cow with resistance", lambda: meet("cow", "iron_sword", 'active_effects:[{id:"minecraft:resistance",amplifier:1,duration:999}]', act="hit", ticks=15))
    context.case("hit a cow with absorption", lambda: meet("cow", "iron_sword", 'AbsorptionAmount:4f,attributes:[{id:"minecraft:max_absorption",base:20}]', act="hit", ticks=15))
    context.case("hit an armor stand", lambda: meet("armor_stand", "air", act="hit", times=2, ticks=1))

    # Wounds.
    def hurt(command, prepare=(), ticks=3, clocks=False):
        return measure(lambda: (stage.setup(command), server.step(ticks))[1], ["effect clear alice", *prepare], clocks=clocks)
    for name, amount, source, prepare in (
            ("generic", 5, "generic", ()), ("a fraction", 1.26, "generic", ()), ("with resistance", 5, "generic", ["effect give alice resistance infinite 1"]), ("with absorption", 5, "generic", ["effect give alice absorption infinite 0"]),
            ("much absorption", 3, "generic", ["effect give alice absorption infinite 3"]), ("with armor", 5, "mob_attack", ["item replace entity alice armor.chest with iron_chestplate"]),
            ("armor that breaks", 5, "mob_attack", ["item replace entity alice armor.chest with iron_chestplate[damage=239]"]), ("more than the health", 100, "generic", ()),
            ("a totem", 100, "generic", ["item replace entity alice weapon.offhand with totem_of_undying"]), ("death by fall", 100, "fall", ())):
        context.case(f"hurt: {name}", lambda: hurt(f"damage alice {amount} minecraft:{source}", prepare, ticks=10))

    def fight(source, prepare=(), amount=5, ticks=3):
        def act():
            pig = stage.summon("pig", 0.5, FLOOR, 2.5, "NoAI:1b")
            server.step(1)
            stage.setup(f"damage alice {amount} minecraft:{source} by {pig}")
            server.step(ticks)
        return measure(act, ["effect clear alice", *prepare])
    context.case("hurt by a pig", lambda: fight("mob_attack"))
    context.case("killed by a pig", lambda: fight("mob_attack", amount=100, ticks=10))
    context.case("killed by magic of a pig", lambda: fight("indirect_magic", amount=100, ticks=10))

    def second(delay):
        """An earlier hit by a player's victim, then a death: whom does it count for?"""
        def act():
            first = stage.summon("pig", 0.5, FLOOR, 2.5, "NoAI:1b")
            stage.setup("damage alice 5 generic", f"damage {first} 50 minecraft:player_attack by alice")
            other = stage.summon("pig", 0.5, FLOOR, 3.5, "NoAI:1b")
            server.step(delay)
            stage.setup(f"damage alice 100 minecraft:mob_attack by {other}")
            server.step(10)
        return measure(act, ["effect clear alice"])
    for delay in (1, 25):
        context.case(f"wound, a kill and a death after {delay}", lambda: second(delay))
    def hit_player():
        alice.send("use_entity", target=stage.players["bob"].entity, mouse=1, sneaking=False)
        alice.rows()
    for name in ("alice", "bob"):
        context.case(f"one player hits another, for {name}", lambda: measure(lambda: (hit_player(), server.step(3))[1], ["effect clear alice", "effect clear bob", f"tp bob 0.5 {FLOOR} 2 180 0"], name=name))
        context.case(f"one player kills another, for {name}", lambda: measure(lambda: (stage.setup("damage bob 100 minecraft:player_attack by alice"), server.step(10))[1],
                                                                             ["effect clear alice", "effect clear bob", f"tp bob 0.5 {FLOOR} 2 180 0"], name=name))

    # Ways.
    def walk(steps, length, sneaking=False, sprinting=False, prepare=(), height=0., ground=True, down=0.):
        def act():
            if sneaking:
                alice.sneak(True)
            if sprinting:
                alice.send("entity_action", entityId=alice.entity, actionId="start_sprinting", jumpBoost=0)
            y = FLOOR + height
            for number in range(1, steps + 1):
                y -= down
                alice.send("position", x=0.5, y=y, z=0.5 + number * length, flags={"onGround": ground, "hasHorizontalCollision": False})
                server.step(1)
            if sneaking:
                alice.sneak(False)
            if sprinting:
                alice.send("entity_action", entityId=alice.entity, actionId="stop_sprinting", jumpBoost=0)
            server.step(2)
            return {"at": re.sub(r"\s+", "", stage.data("alice", "Pos"))}
        return measure(act, [f"fill -1 {FLOOR} 0 1 {FLOOR + 6} 24 air", *prepare])
    context.case("walk ten blocks", lambda: walk(50, .2))
    context.case("walk in steps below half a hundredth", lambda: walk(50, .004))
    context.case("walk in uneven steps", lambda: walk(30, .137))
    context.case("sneak", lambda: walk(50, .06, sneaking=True))
    context.case("sprint", lambda: walk(36, .28, sprinting=True))
    context.case("fall slowly", lambda: walk(20, 0, height=4, ground=False, down=.2))
    context.case("wade", lambda: walk(30, .1, prepare=[f"fill -1 {FLOOR} 0 1 {FLOOR} 20 water"]))
    context.case("dive", lambda: walk(30, .1, prepare=[f"fill -1 {FLOOR} 0 1 {FLOOR + 3} 20 water"]))
    context.case("climb", lambda: walk(20, 0, prepare=[f"fill 0 {FLOOR} 0 0 {FLOOR + 5} 0 ladder[facing=south]", f"fill 0 {FLOOR} -1 0 {FLOOR + 5} -1 stone"], ground=False, down=-.1))

    # Clocks.
    context.case("forty ticks", lambda: measure(lambda: server.step(40), clocks=True))
    context.case("forty ticks of sneaking", lambda: measure(lambda: (alice.sneak(True), server.step(40), alice.sneak(False), server.step(2))[1], clocks=True))
    context.case("a jump", lambda: measure(lambda: ([(alice.send("position", x=0.5, y=FLOOR + up, z=0.5, flags={"onGround": up == 0, "hasHorizontalCollision": False}), server.step(1)) for up in (.42, .75, 1., .8, .4, 0)], None)[1]))
