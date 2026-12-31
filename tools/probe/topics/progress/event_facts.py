# SPDX-License-Identifier: AGPL-3.0-only
"""Scenes behind the advancements whose criteria look at the creature, block or loot of an event.

Every case returns the events that trackers of one criterion saw, with the ticks since the scene began, and the
advancement criteria that were awarded.
"""
import math
import re

from probekit import ProbeError
from probekit.stage import FLOOR, Stage, entity_is, trackers

CATS = ("tabby", "black", "red", "siamese", "british_shorthair", "calico", "persian", "ragdoll", "white", "jellie", "all_black")
WOLVES = ("pale", "ashen", "black", "chestnut", "rusty", "snowy", "spotted", "striped", "woods")
FROGS = ("cold", "temperate", "warm")
STILL = "NoAI:1b,NoGravity:1b,Silent:1b"
# The banner of a raid captain as the advancement describes it.
PATTERNS = (("rhombus", "cyan"), ("stripe_bottom", "light_gray"), ("stripe_center", "gray"), ("border", "light_gray"),
            ("stripe_middle", "black"), ("half_horizontal", "light_gray"), ("circle", "light_gray"), ("border", "black"))


def prepare(context):
    smokey = lambda value: {"location": [{"condition": "minecraft:location_check", "predicate": {"smokey": value}}]}
    arrow = lambda least: ("killed_by_arrow", {"unique_entity_types": {"min": least}})
    context.server.pack("stage", trackers(
        interacted=("player_interacted_with_entity", {}),
        interacted_baby=("player_interacted_with_entity", {"entity": entity_is(flags={"is_baby": True})}),
        interacted_mended=("player_interacted_with_entity", {"entity": entity_is(equipment={"body": {"items": "minecraft:wolf_armor", "components": {"minecraft:damage": 0}}})}),
        interacted_with=("player_interacted_with_entity", {"item": {"count": {"min": 1}}}),
        interacted_scute=("player_interacted_with_entity", {"item": {"items": "minecraft:armadillo_scute"}}),
        interacted_adult=("player_interacted_with_entity", {"entity": entity_is(flags={"is_baby": False})}),
        picked_up=("thrown_item_picked_up_by_entity", {}),
        picked_up_by_player=("thrown_item_picked_up_by_entity", {"entity": entity_is(type="minecraft:player")}),
        tamed=("tame_animal", {}),
        bred=("bred_animals", {}),
        bred_child=("bred_animals", {"child": entity_is(flags={"is_baby": True})}),
        bred_two=("bred_animals", {"parent": entity_is(flags={"is_baby": False}), "partner": entity_is(flags={"is_baby": False})}),
        used_item=("using_item", {}),
        arrow=arrow(1), arrow_two_kinds=arrow(2), arrow_five_kinds=arrow(5),
        arrow_two_victims=("killed_by_arrow", {"victims": [entity_is(), entity_is()]}),
        rode=("started_riding", {}),
        rode_occupied=("started_riding", {"player": entity_is(vehicle={"passenger": {"type": "minecraft:goat"}})}),
        used_on=("item_used_on_block", {}), used_on_smoke=("item_used_on_block", smokey(True)), used_on_clear=("item_used_on_block", smokey(False)),
        effects=("effects_changed", {}),
        effects_from_axolotl=("effects_changed", {"source": entity_is(type="minecraft:axolotl")}),
        killed=("player_killed_entity", {}),
        crafted=("recipe_crafted", {"recipe_id": "minecraft:decorated_pot"})))


def run(context):
    server = context.server
    stage = Stage(context, "alice", "bob")
    server.setup("time set midnight", "tick rate 100")
    alice, bob = stage.players["alice"], stage.players["bob"]
    snbt = context.version.form("text_component") == "snbt"

    def feed(name, handle, item, tries=1, count=64):
        stage.hold(name, f"{item} {count}")
        for _ in range(tries):
            stage.interact(name, handle)

    # Taming.
    def tame(kind, variant, food, again):
        stage.clear((0, 0), (6, 6))
        result = []
        while len(result) < 1 + again:   # a try succeeds one time in three; one that succeeds at once shows no failure
            pet = stage.summon(kind, 0.5, FLOOR, 2, f'NoAI:1b,variant:"minecraft:{variant}"')
            server.step(2)
            stage.id(pet)
            stage.hold("alice", f"{food} 64")
            stage.events()
            failed = None
            for _ in range(60):
                stage.interact("alice", pet)
                server.step(1)
                found = stage.events()
                if "Owner" in (stage.data(pet) or ""):
                    break
                failed = found
            else:
                raise ProbeError("the animal was not tamed")
            stage.setup("?kill @e[type=!player]")
            if failed is None:
                stage.setup("?advancement revoke alice everything")
                server.step(1)
                stage.events()
                continue
            result.append({"failed": {**failed, "events": [name for name, *_ in failed["events"]]},
                           "tamed": {**found, "events": [name for name, *_ in found["events"]]}})
        return result
    for variant in CATS:
        context.case(f"tame cat {variant}", lambda: tame("cat", variant, "cod", variant == "tabby"))
    for variant in WOLVES:
        context.case(f"tame wolf {variant}", lambda: tame("wolf", variant, "bone", variant == "pale"))

    # Leads on frogs.
    def leash(variant):
        stage.clear((0, 0), (6, 6))
        frog = stage.summon("frog", 0.5, FLOOR, 2, f'NoAI:1b,variant:"minecraft:{variant}"')
        server.step(2)
        stage.hold("alice", "lead 2")
        check = [("husbandry/leash_all_frog_variants", f"minecraft:{one}") for one in FROGS]
        stage.interact("alice", frog)
        server.step(1)
        first = stage.events(check)
        stage.setup("?advancement revoke alice only minecraft:husbandry/leash_all_frog_variants")
        stage.interact("alice", frog)
        server.step(1)
        return {"attach": first, "take off": stage.events(check), "held": stage.held("alice")}
    for variant in FROGS:
        context.case(f"lead on frog {variant}", lambda: leash(variant))

    # What a player with a spyglass looks at.
    def sight(kind, distance, turn=0, between=None):
        stage.clear((0, 0), (-6, -6))
        height = {"parrot": .9, "ghast": 4, "ender_dragon": 8, "cow": 1.4}[kind]
        lift = 0 if kind in ("parrot", "cow") else 12
        where = FLOOR + 1.62 - height / 2 + lift
        other = stage.summon(kind, 0.5, f"{where:.3f}", distance + .5, STILL + (",DragonPhase:10" if kind == "ender_dragon" else ""))
        if between:
            stage.setup(f"fill -1 {FLOOR} 3 1 {FLOOR + 4} 3 {between}")
        stage.setup(f"tp alice 0.5 {FLOOR} 0.5 0 0")
        server.step(3)
        alice.look(turn, -math.degrees(math.atan2(lift, distance)))
        stage.hold("alice", "spyglass")
        server.step(2)
        stage.events()
        alice.use(turn, -math.degrees(math.atan2(lift, distance)))
        server.step(3)
        alice.send("block_dig", status=5, location={"x": 0, "y": 0, "z": 0}, face=0, sequence=0)
        server.step(1)
        found = stage.events()
        return {"used": any(name == "used_item" for name, *_ in found["events"]), "awards": found["awards"], "there": stage.exists(other)}
    for kind, distances in (("parrot", (5, 50, 99, 100, 101, 102, 103, 104, 106)), ("ghast", (5, 50, 101, 103, 105)), ("ender_dragon", (12, 50, 95, 104, 110))):
        for distance in distances:
            context.case(f"spyglass at {kind}, {distance} blocks", lambda: sight(kind, distance))
    context.case("spyglass beside a parrot, 5 blocks", lambda: sight("parrot", 5, turn=8))
    context.case("spyglass just inside the box of a parrot, 5 blocks", lambda: sight("parrot", 5, turn=2.5))
    for block in ("stone", "glass", "tall_grass", "water", "iron_bars", "oak_leaves", "black_stained_glass"):
        context.case(f"spyglass at a parrot behind {block}", lambda: sight("parrot", 6, between=block))

    # One arrow and what it kills.
    TALL = {"phantom": .5, "cow": 1.4, "pig": .9, "sheep": 1.3, "zombie": 1.95, "creeper": 1.7}

    def shoot(kinds, shots=1, weapon="crossbow", strong=()):
        stage.clear((0, 0), (-6, -6))
        stage.setup(f"tp alice 0.5 {FLOOR} 0.5 0 0")
        for index, kind in enumerate(kinds):
            health = f'attributes:[{{id:"minecraft:max_health",base:500}}],Health:500f' if index in strong else "Health:1f"
            stage.summon(kind, 0.5, f"{FLOOR + 1.5 - TALL[kind] / 2:.3f}", 3.5 + 1.8 * index, f"{STILL},{health},PersistenceRequired:1b")
        alice.look(0, 0)
        server.step(3)
        for _ in range(shots):
            piercing = "piercing:4" if shots == 1 else "quick_charge:1"
            enchantments = f"{{{piercing}}}" if snbt else f"{{levels:{{\"minecraft:{piercing.split(':')[0]}\":{piercing.split(':')[1]}}}}}"
            stage.hold("alice", f'crossbow[charged_projectiles=[{{id:"minecraft:arrow",count:1}}],enchantments={enchantments}]')
            server.step(1)
            alice.use(0, 0)
            server.step(15)
        server.step(10)
        return stage.events()
    context.case("one bolt through two phantoms", lambda: shoot(["phantom", "phantom"]))
    context.case("two bolts for two phantoms", lambda: shoot(["phantom", "phantom"], shots=2))
    context.case("one bolt through five kinds", lambda: shoot(["phantom", "cow", "pig", "sheep", "creeper"]))
    context.case("one bolt through four kinds and one again", lambda: shoot(["phantom", "cow", "pig", "sheep", "cow"]))
    context.case("one bolt through five kinds, the third survives", lambda: shoot(["phantom", "cow", "pig", "sheep", "creeper"], strong=(2,)))
    context.case("one bolt through a phantom, a survivor and a phantom", lambda: shoot(["phantom", "cow", "phantom"], strong=(1,)))

    # Gifts to the young and the grown.
    def give(kind, item, baby, boots=False, drop=False):
        stage.clear((0, 0), (-6, -6))
        still = "" if drop else "NoAI:1b,"
        data = still + ("IsImmuneToZombification:1b,CanPickUpLoot:1b," + ("IsBaby:1b" if baby else "IsBaby:0b") if kind == "piglin" else f"Age:{-24000 if baby else 0}")
        other = stage.summon(kind, 0.5, FLOOR, 2, data)
        if boots:
            stage.hold("alice", "golden_boots", "armor.feet")
        stage.hold("alice", f"{item} 2")
        server.step(2)
        stage.id(other)
        stage.events()
        if drop:
            alice.look(0, 60)
            alice.send("block_dig", status=4, location={"x": 0, "y": 0, "z": 0}, face=0, sequence=0)
            server.step(60)
        else:
            stage.interact("alice", other)
            server.step(1)
        found = stage.events([("nether/distract_piglin", "distract_piglin"), ("nether/distract_piglin", "distract_piglin_directly")])
        return {"checked": found["checked"], "on the ground": server.ask("execute as @e[type=item] run data get entity @s Item.id"), "in its hands": re.findall(r'id: "([^"]+)', (stage.data(other, "equipment") or "") + (stage.data(other, "HandItems") or "") + (stage.data(other, "Inventory") or "")), "events": sorted({name for name, *_ in found["events"]}), "awards": found["awards"], "held": stage.held("alice")}
    for baby in (True, False):
        age = "baby" if baby else "adult"
        context.case(f"torchflower seeds to a {age} sniffer", lambda: give("sniffer", "torchflower_seeds", baby))
        for boots in (False, True):
            dress = ", with golden boots" if boots else ""
            context.case(f"gold to a {age} piglin{dress}", lambda: give("piglin", "gold_ingot", baby, boots))
            context.case(f"gold dropped before a {age} piglin{dress}", lambda: give("piglin", "gold_ingot", baby, boots, drop=True))

    # Parents.
    def breed(kind, food, second="alice", owners=False, ticks=260):
        stage.clear((0, 0), (1, -1))
        stage.setup(f"fill -2 {FLOOR} 1 2 {FLOOR} 4 oak_fence", f"fill -1 {FLOOR} 2 1 {FLOOR} 3 air",
                    f"tp alice 0.5 {FLOOR} 0.5", f"tp bob 1.5 {FLOOR} 0.5")
        first = stage.summon(kind, 0, FLOOR, 2.6, "")
        other = stage.summon(kind, 1, FLOOR, 2.6, "")
        if owners:
            stage.setup(f"data modify entity {first} Owner set from entity alice UUID", f"data modify entity {other} Owner set from entity {second} UUID")
        server.step(2)
        stage.events()
        feed("alice", first, food)
        feed(second, other, food)
        server.step(ticks)
        found = stage.events()
        babies = server.ask(f"execute if entity @e[type={kind}]")
        return {**found, "count": babies, "eggs": server.ask("execute if entity @e[type=item]")}
    for kind, food in (("cow", "wheat"), ("frog", "slime_ball"), ("turtle", "seagrass"), ("sniffer", "torchflower_seeds")):
        for second in ("alice", "bob"):
            context.case(f"breed {kind}, fed by alice and {second}", lambda: breed(kind, food, second, ticks=900 if kind == "sniffer" else 260))
    # Which of the two feeders gets the credit depends on the parent that comes first.
    for run in range(6):
        context.case(f"breed pigs, fed by alice and bob, run {run + 1}", lambda: breed("pig", "carrot", "bob"))
    for second in ("alice", "bob"):
        context.case(f"breed cats of alice and {second}", lambda: breed("cat", "cod", second, owners=True))

    # Boats.
    def board(passenger, first="passenger", again=False):
        stage.clear((0, 0), (-6, -6))
        boat = stage.summon("oak_boat", 0.5, FLOOR, 2)
        server.step(2)
        rider = stage.summon(passenger, 0.5, FLOOR, 2, "NoAI:1b") if passenger else None
        if rider and first == "passenger":
            stage.setup(f"ride {rider} mount {boat}")
        server.step(2)
        stage.events()
        stage.interact("alice", boat)
        server.step(2)
        result = {"boards": stage.events()}
        if rider and first == "player":
            stage.setup(f"ride {rider} mount {boat}")
            server.step(2)
            result["the other follows"] = stage.events()
        if again:
            stage.setup("ride alice dismount")
            server.step(2)
            stage.interact("alice", boat)
            server.step(2)
            result["boards again"] = stage.events()
        return result
    context.case("board an empty boat", lambda: board(None))
    context.case("board a boat with a goat", lambda: board("goat"))
    context.case("board a boat with a sheep", lambda: board("sheep"))
    context.case("board a boat before a goat, then again", lambda: board("goat", "player", True))

    # Smoke below a hive.
    def harvest(nest="bee_nest", item="glass_bottle", fire="campfire[lit=true]", depth=1, extra=None):
        stage.clear((0, 0), (-6, -6), height=12)
        y = FLOOR + 7
        stage.setup(f"fill 0 {y} 0 0 {y} 0 stone", f"tp alice 0.5 {y + 1} 0.5", f"setblock 0 {y + 1} 2 {nest}[honey_level=5]")
        if fire:
            stage.setup(f"setblock 0 {y + 1 - depth} 2 {fire}")
        if extra:
            stage.setup(f"setblock 0 {y + 1 - extra[0]} 2 {extra[1]}")
        stage.hold("alice", item)
        server.step(2)
        stage.events()
        alice.use_on(0, y + 1, 2, face=2)
        server.step(1)
        found = stage.events()
        return {"events": [name for name, *_ in found["events"]], "awards": found["awards"]}
    context.case("honey over a campfire", lambda: harvest())
    context.case("honey without a fire", lambda: harvest(fire=None))
    context.case("honey over an unlit campfire", lambda: harvest(fire="campfire[lit=false]"))
    context.case("honey over a soul campfire", lambda: harvest(fire="soul_campfire[lit=true]"))
    context.case("honey over fire", lambda: harvest(fire="magma_block"))
    for depth in (4, 5, 6):
        context.case(f"honey {depth} above a campfire", lambda: harvest(depth=depth))
    for block in ("stone", "red_carpet", "glass", "oak_slab[type=bottom]", "oak_fence", "hopper", "water"):
        context.case(f"honey over a campfire under {block}", lambda: harvest(depth=3, extra=(2, block)))
        context.case(f"honey over a campfire with {block} at the hive", lambda: harvest(depth=3, extra=(1, block)))
    context.case("honey from a hive over a campfire", lambda: harvest(nest="beehive"))
    context.case("comb over a campfire", lambda: harvest(item="shears"))

    # The thanks of an axolotl.
    def thanks(distance, before=(), cause="player_attack by alice"):
        stage.clear((0, 0), (-6, -6))
        stage.setup(f"fill -3 {FLOOR} 2 3 {FLOOR + 2} 8 glass", f"fill -2 {FLOOR} 3 2 {FLOOR + 1} 7 water", f"tp alice 0.5 {FLOOR + 3} 5.5")
        stage.setup(f"fill -2 {FLOOR + 2} 3 2 {FLOOR + 2} 7 water", f"setblock 0 {FLOOR + 2} 5 stone", "effect clear alice")
        victim = stage.summon("tropical_fish", 0.5, FLOOR + .2, 5, 'attributes:[{id:"minecraft:max_health",base:900}],Health:900f,NoAI:1b')
        friend = stage.summon("axolotl", 0.5, FLOOR + .2, 3.6)
        for _ in range(20):
            server.step(20)
            if (fought := float(re.search(r"[\d.]+", stage.data(victim, "Health")).group(0)) < 900):
                break
        if distance:
            stage.setup(f"tp alice 0.5 {FLOOR} {5.5 + distance}")
        stage.setup(*(f"effect give alice {effect}" for effect in before))
        server.step(1)
        stage.events()
        effects = lambda: re.sub(r"\s+", " ", stage.data("alice", "active_effects") or "none")
        now = effects()
        stage.setup(f"damage {victim} 5000 {cause}")
        server.step(2)
        found = stage.events()
        return {"the axolotl had bitten": fought, "effects before": now, "effects": effects(), **found, "axolotl": stage.exists(friend)}
    context.case("kill the prey of an axolotl", lambda: thanks(0))
    for distance in (15, 18, 19, 20, 21, 22, 25):
        context.case(f"kill the prey of an axolotl, {distance} blocks away", lambda: thanks(distance))
    context.case("the prey of an axolotl dies by itself", lambda: thanks(0, cause="generic_kill"))
    context.case("kill the prey of an axolotl with regeneration", lambda: thanks(0, ("regeneration 5 0", "mining_fatigue 100 1")))
    context.case("kill the prey of an axolotl with long regeneration", lambda: thanks(0, ("regeneration 119 0",)))
    context.case("kill the prey of an axolotl with strong regeneration", lambda: thanks(0, ("regeneration 5 2",)))

    # Wolf armor.
    def mend(damage, who="alice", uses=1):
        stage.clear((0, 0), (1, 0))
        piece = f'{{id:"minecraft:wolf_armor",count:1,components:{{"minecraft:damage":{damage}}}}}'
        wolf = stage.summon("wolf", 0.5, FLOOR, 2, "NoAI:1b,Sitting:1b")
        stage.setup(f"data modify entity {wolf} Owner set from entity alice UUID",
                    f"item replace entity {wolf} armor.body with wolf_armor[damage={damage}]")
        stage.hold(who, "armadillo_scute 8")
        server.step(2)
        stage.id(wolf)
        stage.events()
        result = []
        for _ in range(uses):
            stage.interact(who, wolf)
            server.step(1)
            found = stage.events()
            worn = " ".join(server.ask(f"execute if items entity {wolf} armor.body wolf_armor[damage=0]"))
            result.append({"events": [name for name, *_ in found["events"]], "awards": found["awards"], "held": stage.held(who),
                           "whole": "passed" in worn})
        return result
    context.case("mend wolf armor in two steps", lambda: mend(12, uses=3))
    context.case("mend whole wolf armor", lambda: mend(0))
    context.case("mend the wolf armor of another", lambda: mend(4, "bob"))

    # Captains.
    def captain(name=True, swap=False, kind="pillager", item="white_banner", hand=False, by="attack"):
        stage.clear((0, 0), (-6, -6))
        patterns = list(PATTERNS)
        if swap:
            patterns[0], patterns[1] = patterns[1], patterns[0]
        layers = ",".join(f'{{pattern:"minecraft:{pattern}",color:"{color}"}}' for pattern, color in patterns)
        title = stage.text({"translate": "block.minecraft.ominous_banner"})
        components = f"banner_patterns=[{layers}]" + (f",item_name={title}" if name else "")
        other = stage.summon(kind, 0.5, FLOOR, 2, "NoAI:1b,Health:0.5f")
        stage.setup(f"item replace entity {other} {'weapon.offhand' if hand else 'armor.head'} with {item}[{components}]")
        server.step(20)
        stage.events()
        stage.attack("alice", other)
        server.step(1)
        found = stage.events()
        return {"events": [one for one, *_ in found["events"]], "awards": found["awards"]}
    context.case("kill a captain", lambda: captain())
    context.case("kill a captain without the banner's name", lambda: captain(name=False))
    context.case("kill a captain with two layers changed", lambda: captain(swap=True))
    context.case("kill a zombie with the banner", lambda: captain(kind="zombie"))
    context.case("kill a pillager with the banner in its hand", lambda: captain(hand=True))
    context.case("kill a pillager with a black banner", lambda: captain(item="black_banner"))

    # Buried loot.
    def brush(block, table, strokes=12):
        stage.clear((0, 0), (-6, -6))
        stage.setup("tick rate 20", f"tp alice 0.5 {FLOOR} 0.5", f"setblock 0 {FLOOR} 2 {block}" + (f'{{LootTable:"minecraft:archaeology/{table}",LootTableSeed:3L}}' if table else ""))
        stage.hold("alice", "brush")
        alice.look(0, 53)
        server.step(2)
        stage.events()
        alice.look(0, 40)
        alice.use_on(0, FLOOR, 2, face=2)
        # Strokes come every ten ticks, and the use of the item ends after 200, also counted while the clock stands.
        server.step(strokes * 10 + 5)
        done = stage.events()
        # Holding the brush goes on telling of the item's use.
        quiet = lambda found: {**found, "events": [event for event in found["events"] if event[0] != "used_item"]}
        stage.setup("?tp @e[type=item] alice")
        server.step(45)
        found = stage.events([("adventure/salvage_sherd", one) for one in (table, "has_sherd") if one])
        stage.setup("tick rate 100")
        item = stage.data("alice", "Inventory") or ""
        return {"brushed": quiet(done), "picked up": quiet(found), "items": sorted(set(re.findall(r'id: "minecraft:([a-z_]+)"', item)) - {"brush"}),
                "block": [name for name in dict.fromkeys(("sand", "gravel", block)) if "passed" in " ".join(server.ask(f"execute if block 0 {FLOOR} 2 {name}"))]}
    for block, table in (("suspicious_sand", "desert_pyramid"), ("suspicious_sand", "desert_well"), ("suspicious_sand", "ocean_ruin_warm"),
                         ("suspicious_gravel", "ocean_ruin_cold"), ("suspicious_gravel", "trail_ruins_common"), ("suspicious_gravel", "trail_ruins_rare")):
        context.case(f"brush {table}", lambda: brush(block, table))
    context.case("brush desert_pyramid with two strokes", lambda: brush("suspicious_sand", "desert_pyramid", 2))
    context.case("brush plain sand", lambda: brush("sand", None))

    # Pots.
    def pot(parts, shift=False, sets=2):
        stage.clear((0, 0), (-6, -6))
        stage.setup(f"tp alice 0.5 {FLOOR} 0.5", f"setblock 0 {FLOOR} 2 crafting_table")
        for index, item in enumerate(parts):
            stage.hold("alice", f"{item} {sets if shift else 1}", f"hotbar.{index}")
        server.step(2)
        stage.events()
        alice.use_on(0, FLOOR, 2, face=2)
        window = [params["windowId"] for rows in stage.read().values() for kind, packet, params in rows if packet == "open_window"][-1]
        for index, cell in enumerate((2, 4, 6, 8)):
            alice.click(window, 37 + index)
            alice.click(window, cell)
        stage.read()
        laid = stage.events()
        alice.click(window, 0, mode=1 if shift else 0)
        server.step(1)
        taken = stage.events()
        alice.close(window)
        server.step(1)
        return {"laid": laid, "taken": taken, "inventory": re.sub(r"\s+", " ", stage.data("alice", "Inventory") or "")}
    sherds = ["angler_pottery_sherd", "archer_pottery_sherd", "arms_up_pottery_sherd", "blade_pottery_sherd"]
    context.case("pot of four sherds", lambda: pot(sherds))
    for sets in (1, 2, 3):
        context.case(f"pots of {sets} times four sherds, all at once", lambda: pot(sherds, True, sets))
    context.case("pot of one kind of sherd", lambda: pot([sherds[0]] * 4))
    context.case("pot of bricks", lambda: pot(["brick"] * 4))
    context.case("pot of three sherds and a brick", lambda: pot(sherds[:3] + ["brick"]))
