# SPDX-License-Identifier: AGPL-3.0-only
"""Compare both demands and restock clocks at work, on return, at dawn and at the next work.
A jump before trading is catch-up demand. A fresh limit only after reload suggests a resident
timer. The same demand with different quotes isolates the customer adjustment. The apple cure
is shortened after it starts. Shift-click a four-use offer with no promotion XP. The other
offer stays untouched. Read the actual uses and refills before grouping results.
Seed 383, two trials for every combination of three refill counts, three customers and two
load treatments. The clock advances naturally across dawn.
"""
from probekit.merchants import cure, open_window, seller
from probekit.scenes import MENU, Scene, entity, history, journal, player_slots, unload

FIELDS = "Offers LastRestock RestocksToday Brain Gossips Xp"
SALE = ('{buy:{id:"minecraft:emerald",count:6},buyB:{id:"minecraft:book",count:2},'
        'sell:{id:"minecraft:clock",count:1},uses:0,maxUses:4,xp:0,priceMultiplier:0.2f,rewardExp:0b}')


def prepare(context):
    journal(context, {"seller": ("@e[type=villager,limit=1]", FIELDS)})


def run(context):
    server = context.server
    stage = Scene(context, "alice", packets=MENU)
    alice = stage.players["alice"]

    def refill(wanted, away, customer):
        stage.clear((.5, .5))
        stage.setup("time set 3000", "fill -1 -60 1 1 -58 3 stone", "fill 0 -60 2 0 -59 2 air",
                    "setblock 0 -59 1 air", "setblock 0 -60 3 lectern")
        if customer == "hero":
            stage.setup("effect give alice hero_of_the_village infinite 0 true")
        who = cure(stage, "librarian", SALE) if customer == "cured" else seller(stage, "villager", ",Xp:1", sale=SALE)
        server.step(400)

        def shop(buy):
            if buy:
                stage.setup("?clear alice", "item replace entity alice hotbar.0 with emerald 64",
                            "item replace entity alice hotbar.1 with book 8")
            window, quote = open_window(stage, who)
            if buy:
                alice.send("select_trade", slot=0)
                alice.click(window, 2, mode=1)
            alice.close(window)
            return {"quote": quote, "closed": stage.take(), "slots": player_slots(server),
                    "seller": entity(server, who, FIELDS)}

        row = {"start": entity(server, who, FIELDS), "work": []}
        for _ in range(wanted):
            sale = shop(True)
            row["work"].append(sale)
            sale["ticks"] = []
            for _ in range(20):
                changes = history(server, 200)
                sale["ticks"].extend(changes)
                if not changes[-1]["seller"]["Offers"]["Recipes"][0].get("uses", 0):
                    break
        stage.setup("time set 23980")
        row["evening"] = shop(True)
        if away:
            row["absent"] = unload(stage, 0, 0, [who], lambda: server.step(100))
            stage.setup("tp alice 0.5 -60 0.5")
            alice.look(0, 0)
            server.step(3)
        row["before dawn"] = entity(server, who, FIELDS)
        server.rules(daylight_cycle=True)
        try:
            row["next day"] = history(server, 5000, batch=500)
        finally:
            server.rules(daylight_cycle=False)
        row["next quote"] = shop(False)
        return row

    for count in (0, 1, 2):
        for away in (False, True):
            for customer in ("plain", "hero", "cured"):
                for i in range(2):
                    context.case(f"{customer} {count} refills unloaded {away} trial {i}", lambda: refill(count, away, customer))
