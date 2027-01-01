# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 1729. Draw 40 fresh sellers per job, level and biome, and 80 traders.
Compare the full recipe distributions to the ordinary world. Missing fixed
books or a second payment change the offer generator. Different uses with
identical stock implicate the window instead. Use one controlled two-price
offer one XP below each promotion to distinguish charging, restocking,
customer ownership and persistence. Map targets need the normal-world scene.
"""
from probekit.scene import WINDOW, body, data, packets, restart, samples, window
from probekit.stage import Stage

JOBS = (("swamp", "librarian", "lectern"), ("snow", "armorer", "blast_furnace"),
        ("taiga", "armorer", "blast_furnace"))
STATE = "Offers.Recipes VillagerData Xp LastRestock RestocksToday"
COST = ('Offers:{Recipes:[{buy:{id:"minecraft:emerald",count:2},buyB:{id:"minecraft:book",count:1},'
        'sell:{id:"minecraft:clock",count:1},maxUses:2,uses:0,xp:1,rewardExp:1b,priceMultiplier:0.05f}]}')


def job(biome, profession, level):
    return f'VillagerData:{{type:"minecraft:{biome}",profession:"minecraft:{profession}",level:{level}}}'


def run(context):
    s = context.server
    s.setup("tick rate 100")

    def draw(kind, extra, count):
        result = []
        for _ in range(count // 10):
            batch = [f"summon {kind} 1 -60 1 {{Tags:[seller],NoAI:1b,Silent:1b{extra}}}",
                     "data get entity @e[tag=seller,limit=1] Offers.Recipes", "kill @e[tag=seller]"]
            replies = s.answers(batch * 10, asking=True)
            result.extend(data(row, optional=True) for row in replies[1::3])
            s.step()
        return result

    for biome, profession, _ in (*JOBS, ("plains", "cartographer", "")):
        for level in range(1, 6):
            desc = job(biome, profession, level)
            context.case(f"{biome} {profession} {level}", lambda: draw("villager", ",Xp:300," + desc, 40))
    context.case("travelling stock", lambda: draw("wandering_trader", "", 80))
    stage = Stage(context, "alice", "bob")
    alice, bob = stage.players.values()

    def report(c, rows=None):
        return packets(context, c.rows() if rows is None else rows, WINDOW + ("trade_list", "experience"))

    def open_for(c, target, result, key):
        c.send("use_entity", target=target, mouse=0, hand=0, sneaking=False)
        rows = c.rows()
        result[key] = report(c, rows)
        return window(rows)

    def shop(biome, profession, station, level, xp, mode):
        stage.clear((.5, -1.5), (1.5, -1.5))
        s.setup("time set 3000", "fill -1 -60 0 1 -58 2 glass", "fill 0 -60 1 0 -59 1 air",
                "setblock 0 -59 0 air", f"setblock 0 -60 2 {station}")
        trader = mode == "trader"
        who = (stage.summon("wandering_trader", .5, -60, 1.5, "NoAI:1b,Tags:[buyer]") if trader else
               stage.summon("villager", .5, -60, 1.5,
                            f"{job(biome, profession, level)},Tags:[buyer],Xp:{xp},{COST}"))
        s.step(2)
        target = stage.id(who)
        offers = body(s, who, "Offers.Recipes")["Offers.Recipes"]
        result = {"stock": offers}
        # Choose a plain item that can be paid for by /give.
        slot = next((i for i, deal in enumerate(offers) if all(
            not deal.get(key, {}).get("components") for key in ("buy", "buyB"))), None)
        if slot is None:
            return result
        for key in ("buy", "buyB"):
            price = offers[slot].get(key)
            if price:
                s.setup(f"give alice {price['id']} {price.get('count', 1) * offers[slot].get('maxUses', 2)}")
        s.setup("gamemode spectator bob")
        if mode == "creative":
            s.setup("gamemode creative alice")
        s.step()
        stage.read()
        spectator = open_for(bob, target, result, "spectator")
        if spectator is not None:
            bob.close(spectator)
        s.setup("gamemode survival bob")
        win = open_for(alice, target, result, "owner")
        second = open_for(bob, target, result, "contender")
        if second is not None:
            bob.close(second)
        if win is not None:
            result["attempts"] = []
            for n in range(2):
                alice.send("select_trade", slot=slot)
                chosen = report(alice)
                if mode == "full" and n == 0:
                    s.setup("give alice cobblestone 2304")
                    s.step()
                alice.click(win, 2, mode=1)
                result["attempts"].append([chosen, report(alice), body(s, who, "Offers.Recipes Xp", optional=True),
                                           body(s, "alice", "Inventory XpTotal")])
                if mode == "full":
                    s.setup("?clear alice cobblestone")
            if mode == "death":
                s.setup("kill alice")
                s.step()
                result["death"] = [report(alice), report(bob)]
                alice.send("client_command", actionId="perform_respawn")
            else:
                alice.close(win)
            alice.request(op="settle")
        result["after"] = samples(s, 45, lambda t: body(s, who, "Xp VillagerData Offers.Recipes", optional=True))
        second = open_for(bob, target, result, "successor")
        if second is not None:
            bob.close(second)
        if mode == "restock":
            result["pre"] = body(s, who, STATE)
            s.step(2600)
            result["work"] = body(s, who, STATE)
        return result

    for biome, profession, station in JOBS:
        for level, xp in enumerate((9, 69, 149, 249), 1):
            context.case(f"promote {biome} {level}", lambda: shop(biome, profession, station, level, xp, "normal"))
    for mode in ("trader", "full", "creative", "death", "restock"):
        context.case(mode, lambda: shop(*JOBS[0], 2, 20, mode))
    restart(s)
    s.load(0, 0, 15, 15)
    s.step(5)
    context.case("retained stock", lambda: body(s, "@e[tag=buyer,limit=1]", STATE, optional=True))
