# SPDX-License-Identifier: AGPL-3.0-only
"""Villagers with real food and beds, bitten villagers, cures, and gossip between two villagers."""
from probekit import snbt
from probekit.stage import FLOOR, Stage


def run(context):
    server = context.server
    stage = Stage(context, "alice")
    stage.setup("tick rate 100")
    customer = ",".join(map(str, stage.uuid("alice")))
    read = lambda handle: snbt.answer(server.ask(f"data get entity {handle}"))

    def reset(time=1000, wide=8, deep=8):
        stage.setup("?kill @e[type=!player]", f"tp alice 100.5 {FLOOR} -30.5")
        server.step(1)
        stage.setup("?kill @e[type=!player]", f"time set {time}", f"fill -1 {FLOOR - 1} -1 {wide} {FLOOR + 3} {deep} stone",
                    f"fill 0 {FLOOR} 0 {wide - 1} {FLOOR + 2} {deep - 1} air")

    def bed(x, z):
        return [f"setblock {x} {FLOOR} {z + 1} red_bed[facing=north,part=foot]", f"setblock {x} {FLOOR} {z} red_bed[facing=north,part=head]"]

    def villager(x, z, extra="", profession="nitwit"):
        return stage.summon("villager", x + .5, FLOOR, z + .5, f'Silent:1b,{extra}VillagerData:{{profession:"minecraft:{profession}",level:1,type:"minecraft:plains"}}')

    pack = lambda food: "Inventory:[" + ",".join(f'{{id:"minecraft:{item}",count:{count}}}' for item, count in food) + "],"

    # Two parents with food in their pockets and three beds.
    def court(food, beds=3, third="free", ticks=2400, points=0):
        reset(time=6000)
        spots = [(0, 6), (3, 6), (6, 6)][:beds]
        for x, z in spots:
            stage.setup(*bed(x, z))
        meal = f"FoodLevel:{points}b," + pack(food)
        pair = [villager(x, 2, meal, profession="none") for x in (2, 4)]
        if third == "walled":
            stage.setup(f"fill 5 {FLOOR} 5 5 {FLOOR + 2} 7 stone", f"fill 5 {FLOOR} 5 7 {FLOOR + 2} 5 stone")
        elif third == "covered":
            stage.setup(f"setblock 6 {FLOOR + 1} 6 stone")
        elif third == "taken":
            stage.setup(f"setblock 6 {FLOOR} 6 red_bed[facing=north,part=head,occupied=true]", f"?setblock 6 {FLOOR} 7 red_bed[facing=north,part=foot,occupied=true]")
        begin, born = server.game_time(), None
        for _ in range(ticks // 20):
            server.step(20)
            if "count: 3" in " ".join(server.ask("execute if entity @e[type=villager]")):
                born = server.game_time() - begin
                break
        left = [read(one) for one in pair]
        server.step(200)
        ages = [snbt.answer(row) for row in server.answers([f"data get entity {one} Age" for one in pair])]
        homes = " ".join(server.ask("execute as @e[type=villager] run data get entity @s Brain.memories.\"minecraft:home\".value.pos"))
        return {"born after": born, "food points": [one.get("FoodLevel") for one in left], "ages": [one.get("Age") for one in left], "ages 200 later": ages,
                "pockets": [[[stack["id"], stack["count"]] for stack in one.get("Inventory", [])] for one in left], "beds remembered": homes.count("entity data")}

    # The food point controls from the settlement hall, now in the same room
    # and at the same hour as the meals below.
    for points, beds in ((12, 3), (11, 3), (12, 2)):
        context.case(f"a pair with {points} food points each and {beds} beds", lambda: court([], beds=beds, points=points))
    meals = {"nothing": [], "3 bread": [("bread", 3)], "2 bread": [("bread", 2)], "4 bread": [("bread", 4)], "6 bread": [("bread", 6)], "12 carrots": [("carrot", 12)], "11 carrots": [("carrot", 11)],
             "12 potatoes": [("potato", 12)], "12 beetroots": [("beetroot", 12)], "24 beetroots": [("beetroot", 24)], "2 bread and 4 carrots": [("bread", 2), ("carrot", 4)],
             "20 wheat": [("wheat", 20)], "64 bread": [("bread", 64)]}
    for name, food in meals.items():
        context.case(f"a pair with {name} each", lambda: court(food))
    for number in (2, 3):
        context.case(f"a pair with 3 bread each, run {number}", lambda: court([("bread", 3)]))
    for third in ("walled", "covered", "taken"):
        context.case(f"a pair, the third bed {third}", lambda: court([("bread", 3)], third=third, ticks=1600))
    context.case("a pair with two beds", lambda: court([("bread", 3)], beds=2, ticks=1600))
    context.case("a pair without beds", lambda: court([("bread", 3)], beds=0, ticks=1600))

    # Keep both in reach, with no beds or crops. Count what lies on the
    # ground as well as what each holds when the receiver cannot pick it up.
    def share(carrots, full=False, griefing=True):
        reset(time=10000, wide=3, deep=1)
        pockets = [("wheat_seeds", 64)] * 8 if full else []
        giver = villager(0, 0, "CanPickUpLoot:1b," + pack([("carrot", carrots)]))
        receiver = villager(2, 0, "CanPickUpLoot:1b," + pack(pockets))
        commands = [f"data get entity {one} {path}" for one in (giver, receiver) for path in ("Inventory", "FoodLevel")]
        commands.append("execute as @e[type=item] run data get entity @s Item")
        server.rules(mob_griefing=griefing)
        try:
            log = []
            for ticks in range(0, 2401, 20):
                if ticks:
                    server.step(20)
                *fields, drops = server.answers(commands)
                now = [snbt.answer(row) for row in fields]
                now.append(sorted(stack["count"] for line in drops if (stack := snbt.answer([line])) and stack["id"] == "minecraft:carrot"))
                if not log or now != log[-1][1]:
                    log.append([ticks, now])
            return log
        finally:
            server.rules(mob_griefing=True)
    for count in (24, 25, 32, 33, 64):
        context.case(f"sharing {count} carrots", lambda: share(count))
    context.case("sharing 64 carrots with a full inventory", lambda: share(64, full=True))
    context.case("sharing 64 carrots without mob griefing", lambda: share(64, griefing=False))

    # What a zombie leaves.
    offers = ('Offers:{Recipes:[{buy:{id:"minecraft:paper",count:24},sell:{id:"minecraft:emerald",count:1},maxUses:16,uses:3,xp:2,'
              f'priceMultiplier:.05f,rewardExp:1b,demand:4,specialPrice:0}}]}},Gossips:[{{Target:[I;{customer}],Type:"major_negative",Value:30}}],')
    keep = ("VillagerData", "Offers", "Gossips", "Xp", "Age", "IsBaby", "ConversionTime", "CustomName", "CustomNameVisible", "PersistenceRequired", "CanPickUpLoot",
            "Inventory", "FoodLevel", "active_effects", "Health", "UUID", "Tags", "LeftHanded", "equipment", "HandItems", "ArmorItems", "NoAI", "Fire", "LastGossipDecay", "RestocksToday", "LastRestock")

    def bitten(difficulty, extra="", kind="zombie", times=20, name=None):
        stage.setup(f"difficulty {difficulty}")
        turned, first = 0, None
        for _ in range(times):
            reset()
            who = stage.summon("villager", 2.5, FLOOR, 2.5, f'{offers}Xp:70,FoodLevel:5b,{pack([("bread", 2)])}Tags:["marked"],{extra}VillagerData:{{profession:"minecraft:librarian",level:3,type:"minecraft:taiga"}}')
            biter = stage.summon(kind, 5.5, FLOOR, 2.5, 'NoAI:1b,Silent:1b,Tags:["biter"]')
            server.step(1)
            before = read(who)
            stage.setup(f"damage {who} 100 minecraft:mob_attack by {biter}")
            server.step(1)
            after = snbt.answer(server.ask("data get entity @e[type=zombie_villager,tag=!biter,limit=1]"))
            if after:
                turned += 1
                if first is None:
                    first = {"before": {key: before[key] for key in keep if key in before}, "after": {key: after[key] for key in keep if key in after},
                             "same identity": before["UUID"] == after["UUID"]}
        stage.setup("difficulty normal")
        return {"turned": turned, "of": times, "first": first}
    for difficulty in ("easy", "normal", "hard"):
        context.case(f"bitten villagers, {difficulty}", lambda: bitten(difficulty))
    context.case("a bitten child", lambda: bitten("hard", "Age:-5000,", times=2))
    context.case("a bitten villager with a name", lambda: bitten("hard", f"CustomName:{stage.text({'text': 'Ann'})},CustomNameVisible:1b,PersistenceRequired:1b,", times=1))
    for kind in ("husk", "drowned", "zombie_villager"):
        context.case(f"bitten by a {kind}", lambda: bitten("hard", kind=kind, times=2))
    context.case("bitten by a zombie villager on easy", lambda: bitten("easy", kind="zombie_villager", times=2))

    # The cure.
    def cure(around=(), wait=1200, gossip=True, again=False, by_hand=False):
        reset(wide=12, deep=12)
        stage.setup(*around)
        who = stage.summon("zombie_villager", 5.5, FLOOR, 5.5, f'NoAI:1b,Silent:1b,{offers}Xp:70,Tags:["marked"],VillagerData:{{profession:"minecraft:librarian",level:3,type:"minecraft:taiga"}},'
                           'active_effects:[{id:"minecraft:weakness",duration:900}]')
        stage.setup(f"tp alice 5.5 {FLOOR} 3.5 0 0", "gamemode survival alice", "item replace entity alice weapon.mainhand with golden_apple 2")
        server.step(1)
        stage.players["alice"].look(0, 0)   # the columns around a player follow its own next move
        server.step(5)
        stage.interact("alice", who)
        server.step(1)
        begun = read(who)
        given = begun.get("ConversionTime")
        if wait is not None:
            stage.setup(f"data modify entity {who} ConversionTime set value {wait}")
        begin, result = server.game_time(), None
        for _ in range((wait or 7000) // 20 + 40):
            server.step(20)
            now = snbt.answer(server.ask("data get entity @e[type=villager,limit=1]"))
            if now:
                result = {"after": server.game_time() - begin, "is": {key: now[key] for key in keep if key in now}}
                break
        return {"drawn": given, "effects while shaking": begun.get("active_effects"), "held": stage.held("alice"), "cured": result}
    for number in range(1, 5):
        context.case(f"a cure, run {number}", lambda: cure())
    bars = [f"fill 3 {FLOOR} 7 9 {FLOOR + 1} 7 iron_bars"]
    beds = [one for x in (2, 4, 6, 8) for one in bed(x, 8)]
    for name, around in (("14 iron bars", bars), ("4 beds", beds), ("bars and beds", bars + beds), ("bars five blocks away", [f"fill 0 {FLOOR} 10 11 {FLOOR + 1} 10 iron_bars"])):
        for number in (1, 2, 3):
            context.case(f"a cure by {name}, run {number}", lambda: cure(around, wait=2400))
    for number in (1, 2, 3):
        context.case(f"a cure beside nothing, run {number}", lambda: cure(wait=2400))

    # Gossip between two villagers in one room.
    kinds = ("major_negative", "minor_negative", "minor_positive", "major_positive", "trading")

    def talk(values, late=0, ticks=6000, time=10000):
        reset(time=time, wide=4, deep=4)
        said = "Gossips:[" + ",".join(f'{{Target:[I;{customer}],Type:"{kind}",Value:{value}}}' for kind, value in values.items()) + "],"
        teller = villager(1, 1, said)
        if late:
            server.step(late)
        listener = villager(2, 2)
        begin, last, log = server.game_time(), None, []
        for _ in range(ticks // 20):
            server.step(20)
            now = [sorted([one["Type"], one["Value"]] for one in snbt.answer(row, [])) for row in server.answers([f"data get entity {one} Gossips" for one in (teller, listener)])]
            if now != last:
                log.append([server.game_time() - begin, *now])
                last = now
        return log
    for number in (1, 2):
        context.case(f"gossip of every kind, run {number}", lambda: talk({kind: 100 for kind in kinds}))
    context.case("gossip with a listener that comes 1200 later", lambda: talk({kind: 100 for kind in kinds}, late=1200, ticks=3600))
    context.case("little gossip", lambda: talk({"major_negative": 11, "minor_negative": 21, "minor_positive": 6, "trading": 20}, late=1200, ticks=3600))
    context.case("gossip at work", lambda: talk({kind: 100 for kind in kinds}, late=1200, ticks=2400, time=3000))
