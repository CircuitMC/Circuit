# SPDX-License-Identifier: AGPL-3.0-only
"""World seed 1729. One continuous four-purchase career per workstation.
Start one XP short each time and hold the window open for 45 ticks. Follow
the two initial costs, generated offers, XP, memory and gossip across close.
A delayed promotion belongs to close or the subsequent timer. Repeat one
exhausted offer with zero, one and two attempted refills, for ordinary, hero
and curing customers. Check actual refill counts before interpreting dawn.
"""
import uuid

from probekit.scene import WINDOW, body, packets, window
from probekit.stage import Stage
from topics.experiments.trades import job

WORK = {"armorer": "blast_furnace", "butcher": "smoker", "cartographer": "cartography_table",
        "cleric": "brewing_stand", "farmer": "composter", "fisherman": "barrel", "fletcher": "fletching_table",
        "leatherworker": "cauldron", "librarian": "lectern", "mason": "stonecutter", "shepherd": "loom",
        "toolsmith": "smithing_table", "weaponsmith": "grindstone"}
OFFERS = ('Offers:{Recipes:[{buy:{id:"minecraft:emerald",count:8},buyB:{id:"minecraft:book",count:1},'
          'sell:{id:"minecraft:clock",count:1},uses:0,maxUses:4,xp:1,priceMultiplier:0.1f,rewardExp:1b},'
          '{buy:{id:"minecraft:paper",count:12},sell:{id:"minecraft:emerald",count:1},'
          'uses:0,maxUses:8,xp:1,priceMultiplier:0.05f,rewardExp:1b}]}')
SELLER = "@e[type=villager,limit=1]"


def run(context):
    s = context.server
    s.setup("tick rate 300")
    stage = Stage(context, "alice")
    a = stage.players["alice"]

    def cell(profession, customer):
        stage.clear((.5, -1))
        s.setup("time set 1900", "fill -1 -60 0 1 -58 2 stone", "fill 0 -60 1 0 -59 1 air",
                "setblock 0 -59 0 air", f"setblock 0 -60 2 {WORK[profession]}")
        fixed = f'{job("plains", profession, 1)},Xp:9,{OFFERS},Silent:1b'
        if customer == "cured":
            who = stage.summon("zombie_villager", .5, -60, 1.5, fixed + ',active_effects:[{id:"minecraft:weakness",duration:900}]')
            stage.hold("alice", "golden_apple")
            s.step(3)
            stage.interact("alice", who)
            s.step()
            s.setup(f"data modify entity {who} ConversionTime set value 2")
            s.step(30)
        else:
            stage.summon("villager", .5, -60, 1.5, fixed)
        if customer == "hero":
            s.setup("effect give alice hero_of_the_village infinite 0 true")
        s.step(3)
        # Use the spawned villager's UUID, including the replacement after curing.
        parts = body(s, SELLER, "UUID")["UUID"]
        return stage.id(str(uuid.UUID(bytes=b"".join((i & 0xffffffff).to_bytes(4, "big") for i in parts))))

    def state():
        return [s.game_time(), s.ask("time query daytime"),
                body(s, SELLER, "VillagerData Xp Offers.Recipes Gossips Brain.memories RestocksToday LastRestock"),
                body(s, "alice", "Inventory XpTotal")]

    def trade(target):
        s.setup("give alice emerald 32", "give alice book 4")
        s.step()
        a.rows()
        a.send("use_entity", target=target, mouse=0, hand=0, sneaking=False)
        rows = a.rows()
        result = {"open": packets(context, rows, WINDOW + ("trade_list",)), "initial": state()}
        if (win := window(rows)) is not None:
            a.send("select_trade", slot=0)
            a.request(op="settle")
            a.click(win, 2)
            a.request(op="settle")
            result["purchase"] = state()
            s.step(45)
            result["held"] = [state(), packets(context, a.rows(), WINDOW + ("trade_list", "experience"))]
            a.close(win)
            a.request(op="settle")
            result["closed"] = state()
            for delta in (1, 38, 1, 1):
                s.step(delta)
                result.setdefault("later", []).append(state())
        return result

    def career(profession):
        target = cell(profession, "ordinary")
        result = []
        for xp in (9, 69, 149, 249):
            s.setup(f"?data modify entity {SELLER} Xp set value {xp}")
            result.append(trade(target))
        return result

    for profession in WORK:
        context.case(profession, lambda: career(profession))

    def dawn(customer, refills):
        target = cell("librarian", customer)
        sale = trade(target)
        changes = []
        for i in range(refills + 1):
            s.setup(f"data modify entity {SELLER} Offers.Recipes[0].uses set value 4")
            changes.append(state())
            if i < refills:
                s.setup(f"time set {3000 + i * 3600}")
                s.step(3200)
                changes.append(state())
        s.setup("time set 23999")
        s.rules(daylight_cycle=True)
        for delay in (1, 1, 1999, 1600):
            s.step(delay)
            changes.append(state())
        s.rules(daylight_cycle=False)
        return [sale, changes, trade(target)]

    for customer in ("ordinary", "hero", "cured"):
        for refills in range(3):
            context.case(f"{customer} {refills} refills", lambda: dawn(customer, refills))
