# SPDX-License-Identifier: AGPL-3.0-only
"""A common two-input sale and a census that retains every component and absent field."""
from collections import Counter
import json

from . import ProbeError
from .scenes import BODY, MENU, Scene, entities, entity, full_inventory, handle, player_slots, value

STATIONS = {"armorer": "blast_furnace", "butcher": "smoker", "cartographer": "cartography_table",
            "cleric": "brewing_stand", "farmer": "composter", "fisherman": "barrel", "fletcher": "fletching_table",
            "leatherworker": "cauldron", "librarian": "lectern", "mason": "stonecutter", "shepherd": "loom",
            "toolsmith": "smithing_table", "weaponsmith": "grindstone"}
BIOMES = ("plains", "desert", "jungle", "savanna", "snow", "swamp", "taiga")
SALE = ('{buy:{id:"minecraft:emerald",count:24},buyB:{id:"minecraft:book",count:2},'
        'sell:{id:"minecraft:clock",count:1},uses:0,maxUses:16,xp:65,priceMultiplier:0.2f,rewardExp:1b}')
OTHER = ('{buy:{id:"minecraft:paper",count:12},sell:{id:"minecraft:emerald",count:1},'
         'uses:0,maxUses:12,xp:2,priceMultiplier:0.05f,rewardExp:1b}')


def resident(job="librarian", biome="plains", level=1):
    return f'VillagerData:{{profession:"minecraft:{job}",level:{level},type:"minecraft:{biome}"}}'


def seller(stage, kind, extra="", job="librarian", sale=SALE):
    data = f"Offers:{{Recipes:[{sale},{OTHER}]}}" + extra
    if kind == "villager":
        data += "," + resident(job)
    return stage.summon(kind, .5, -60, 2.5, data)


def cure(stage, job, sale=SALE):
    """Keep the real healer and its gossip. Only shorten the clock after the apple is accepted."""
    server = stage.server
    data = f'{resident(job)},Offers:{{Recipes:[{sale},{OTHER}]}},Xp:1,active_effects:[{{id:"minecraft:weakness",duration:900}}]'
    patient = stage.summon("zombie_villager", .5, -60, 2.5, data)
    stage.hold("alice", "golden_apple")
    server.step(2)
    stage.interact("alice", patient)
    server.step()
    if (value(server.ask(f"data get entity {patient} ConversionTime")) or 0) <= 0:
        raise ProbeError("the apple did not start a cure")
    stage.setup(f"data modify entity {patient} ConversionTime set value 5")
    server.step(12)
    return handle(value(server.ask("data get entity @e[type=villager,limit=1] UUID")))


def open_window(stage, who):
    customer = stage.players["alice"]
    target = stage.id(who)
    stage.take()
    customer.send("use_entity", target=target, mouse=0, hand=0, sneaking=False)
    view = stage.take()
    window = next((p["windowId"] for packet, p in view.get("alice", ()) if packet == "open_window"), None)
    if window is None:
        raise ProbeError(f"no merchant window: {str(view)[:200]}")
    return window, view


def stock(context, copies):
    server = context.server
    server.setup("tick rate 1000")

    def draw(command, size):
        # Reading the recipes draws them. Keep multiplicities within a list as well as across sellers.
        found = Counter()
        for start in range(0, size, 16):
            batch = [command, "data get entity @e[tag=seller,limit=1] Offers.Recipes", "kill @e[tag=seller]"]
            answers = server.answers(batch * min(16, size - start), asking=True)
            for i in range(0, len(answers), 3):
                if any("<--[HERE]" in line for line in answers[i] + answers[i+2]):
                    raise ProbeError("seller command refused")
                recipes = value(answers[i+1])
                if not isinstance(recipes, list):
                    raise ProbeError(f"no recipes for {command}")
                found[json.dumps(recipes, sort_keys=True)] += 1
            server.step(21)
        return [[n, json.loads(offers)] for offers, n in sorted(found.items())]

    for job in STATIONS:
        for level in range(1, 6):
            for biome in BIOMES:
                size = copies(job, level, biome)
                if size:
                    data = 'Tags:["seller"],NoAI:1b,Xp:300,' + resident(job, biome, level)
                    context.case(f"{size} {job} {level} {biome}", lambda: draw(f"summon villager 0.5 -60 0.5 {{{data}}}", size))
    context.case("400 wandering traders", lambda: draw('summon wandering_trader 0.5 -60 0.5 {Tags:["seller"],NoAI:1b}', 400))

    stage = Scene(context, "alice", "bob", packets=BODY + MENU)

    def visit(leave):
        stage.clear((.5, .5), (3.5, .5))
        stage.setup("time set 6000", "fill -1 -60 1 1 -60 3 oak_fence", "setblock 0 -60 2 air")
        who = stage.summon("wandering_trader", .5, -60, 2.5, "DespawnDelay:500")
        server.step(3)
        offers = value(server.ask(f"data get entity {who} Offers.Recipes"))
        if not isinstance(offers, list):
            raise ProbeError("no stock before opening")
        index = next((i for i, sale in enumerate(offers) if sale["buy"]["id"] == "minecraft:emerald" and not sale.get("buyB")), None)
        if index is None:
            return {"offers": offers, "eligible": False}
        full_inventory(server, start=1)
        stage.hold("alice", "emerald 64")
        alice = stage.players["alice"]
        window, opened = open_window(stage, who)
        alice.send("select_trade", slot=index)
        result = {"offers": offers, "index": index, "open": opened, "chosen": stage.take()}
        stage.hold("alice", "stone 64")
        server.step()
        result["before"] = [player_slots(server), stage.take()]
        alice.click(window, 2, mode=1)
        result["shift"] = [stage.take(), entity(server, who, "Offers DespawnDelay")]
        if leave:
            stage.players.pop("alice").quit()
        else:
            alice.close(window)
        server.step(10)
        if leave:
            stage.players["alice"] = server.join("alice", want=("advancements",))
            server.step(3)
        result["end"] = {"seller": entity(server, who, "Offers DespawnDelay"), "slots": player_slots(server),
                         "drops": entities(server, "@e[type=item]", "Item Pos"), "view": stage.take()}
        return result

    for leave in (False, True):
        for i in range(8):
            context.case(f"generated shop full shift disconnect {leave} trial {i}", lambda: visit(leave))
