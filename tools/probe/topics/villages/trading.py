# SPDX-License-Identifier: AGPL-3.0-only
"""A villager with given offers in a cell with a workstation, and one customer.

A price case only opens the window and reads the list of offers. A trade case also takes results and follows the
villager afterwards. Offers that a level adds are random: they are counted, not named.
"""
import re

from probekit import snbt
from probekit.stage import FLOOR, Stage

PAPER = {"buy": ("paper", 24), "sell": ("emerald", 1), "maxUses": 16, "xp": 2, "priceMultiplier": .05}
TOOL = {"buy": ("emerald", 10), "sell": ("stick", 1), "maxUses": 12, "xp": 5, "priceMultiplier": .2}
DEAR = {"buy": ("emerald", 60), "buyB": ("book", 1), "sell": ("clock", 1), "maxUses": 12, "xp": 5, "priceMultiplier": .2}
CHEAP = {"buy": ("emerald", 1), "sell": ("glass", 4), "maxUses": 12, "xp": 10, "priceMultiplier": .05}
GOSSIP = ("major_negative", "minor_negative", "minor_positive", "major_positive", "trading")


def run(context):
    server = context.server
    stage = Stage(context, "alice")
    alice = stage.players["alice"]
    items = context.reports.names("item")
    server.setup("tick rate 100")
    customer = ",".join(map(str, stage.uuid("alice")))

    def offers(*entries):
        stack = lambda pair: f'{{id:"minecraft:{pair[0]}",count:{pair[1]}}}'
        return "Offers:{Recipes:[" + ",".join("{" + ",".join(
            f"{key}:{stack(value) if isinstance(value, tuple) else f'{value}f' if key == 'priceMultiplier' else f'{value}b' if key == 'rewardExp' else value}"
            for key, value in {"rewardExp": 1, "uses": 0, **entry}.items()) + "}" for entry in entries) + "]}"

    def villager(*entries, level=2, xp=20, gossip=(), extra="", profession="librarian", station="lectern", time=3000):
        stage.clear((0, -2))
        stage.setup(f"time set {time}", f"fill -1 {FLOOR} 0 1 {FLOOR + 2} 2 glass", f"fill 0 {FLOOR} 1 0 {FLOOR + 1} 1 air",
                    f"setblock 0 {FLOOR + 1} 0 air", f"setblock 0 {FLOOR} 2 {station or 'glass'}")
        said = ",Gossips:[" + ",".join(f'{{Target:[I;{customer}],Type:"{kind}",Value:{value}}}' for kind, value in gossip) + "]" if gossip else ""
        return stage.summon("villager", 0.5, FLOOR, 1.5, f'Silent:1b,Xp:{xp},VillagerData:{{profession:"minecraft:{profession}",level:{level},'
                            f'type:"minecraft:plains"}},{offers(*entries)}{said}{extra}')

    def stack(value):
        if not value:
            return None
        count = value.get("itemCount", value.get("count", 0))
        number = value.get("itemId", value.get("id"))
        return f"{items[number]} {count}" if count else None

    def told(rows):
        """What the client learns of the window: offers with counts, uses and prices, slots by number."""
        result = []
        for kind, packet, params in rows:
            if kind != "rx":
                continue
            if packet == "trade_list":
                result.append(["offers", params["villagerLevel"], params["experience"], params["isRegularVillager"], params["canRestock"],
                               [[stack(one["inputItem1"]), stack(one["outputItem"]), stack(one.get("inputItem2")), one["tradeDisabled"], one["nbTradeUses"],
                                 one["maximumNbTradeUses"], one["xp"], one["specialPrice"], round(one["priceMultiplier"], 4), one["demand"]] for one in params["trades"]]])
            elif packet == "open_window":
                result.append(["open", re.sub(r"[0-9a-f]{8}-[0-9a-f-]{27}", "U", str(params.get("windowTitle")))])
            elif packet == "close_window":
                result.append(["close"])
            elif packet == "set_slot":
                result.append(["slot", params["slot"], stack(params["item"])])
            elif packet == "window_items":
                result.append(["slots", {str(number): stack(one) for number, one in enumerate(params["items"]) if stack(one)}, stack(params["carriedItem"])])
            elif packet == "experience":
                result.append(["experience", params["totalExperience"]])
        return result

    def open_window(who):
        target = stage.id(who)
        alice.rows()
        alice.send("use_entity", target=target, mouse=0, hand=0, sneaking=False)
        rows = alice.rows()
        window = next((params["windowId"] for kind, packet, params in rows if kind == "rx" and packet == "open_window"), None)
        return window, told(rows)

    def state(who):
        found = snbt.answer(server.ask(f"data get entity {who}"))
        return {"level": found["VillagerData"]["level"], "xp": found["Xp"], "offers": len(found["Offers"]["Recipes"]) if "Offers" in found else 0,
                "first": [[one.get(key, 0) for key in ("uses", "maxUses", "demand", "specialPrice")] for one in found.get("Offers", {}).get("Recipes", [])[:2]],
                "gossip": sorted([one["Type"], one["Value"]] for one in found.get("Gossips", [])),
                "restocks": found.get("RestocksToday"), "restocked": found.get("LastRestock"),
                "effects": sorted([one["id"], one.get("duration"), one.get("amplifier", 0)] for one in found.get("active_effects", []))}

    def price(*entries, hero=None, **setting):
        who = villager(*entries, **setting)
        if hero is not None:
            stage.setup(f"effect give alice hero_of_the_village infinite {hero} true")
        server.step(1)
        window, seen = open_window(who)
        if window is not None:
            alice.close(window)
        found = [row for row in seen if row[0] == "offers"]
        return found[0][1:] if found else seen

    plain = (PAPER, TOOL, DEAR, CHEAP)
    context.case("prices", lambda: price(*plain))
    for level in range(5):
        context.case(f"prices for a hero, level {level + 1}", lambda: price(*plain, hero=level))
    for demand in (-20, -1, 1, 4, 12, 40, 1000):
        context.case(f"prices with demand {demand}", lambda: price(*({**one, "demand": demand} for one in plain)))
    context.case("prices with a stored special price", lambda: price(*({**one, "specialPrice": -5} for one in plain)))
    for kind in GOSSIP:
        for value in (1, 10, 25, 100, 200):
            context.case(f"prices after {kind} {value}", lambda: price(*plain, gossip=[(kind, value)]))
    context.case("prices after mixed gossip", lambda: price(*plain, gossip=[("major_positive", 20), ("minor_positive", 25), ("trading", 10), ("minor_negative", 60)]))
    context.case("prices with demand for a cured customer and hero", lambda: price(*({**one, "demand": 12} for one in plain), gossip=[("major_positive", 20)], hero=0))
    context.case("prices of offers used up", lambda: price(*({**one, "uses": one["maxUses"]} for one in plain)))
    context.case("prices of a master", lambda: price(*plain, level=5, xp=250))
    context.case("offers of a sleeping villager", lambda: price(*plain, time=18000))
    context.case("offers of a child", lambda: price(*plain, extra=",Age:-24000"))
    context.case("no offers", lambda: price(profession="none", level=1, xp=0))
    context.case("nitwit", lambda: price(profession="nitwit", level=1, xp=0))
    context.case("offers after a blow", lambda: struck())

    def struck():
        who = villager(*plain)
        server.step(1)
        stage.setup(f"damage {who} 1 player_attack by alice")
        server.step(1)
        window, seen = open_window(who)
        if window is not None:
            alice.close(window)
        return {"seen": seen, "after": state(who)}

    def trade(*entries, pay=("paper 64",), clicks=((2, 0, 0),), offer=0, after=(1, 20, 39, 40, 41, 60, 100), stay=0, hero=None, **setting):
        """`clicks` in the window are (slot, button, mode); `stay`: ticks before the window closes; `after`: ticks after that."""
        who = villager(*entries, **setting)
        stage.setup("xp set alice 0 points", "xp set alice 0 levels")
        if hero is not None:
            stage.setup(f"effect give alice hero_of_the_village infinite {hero} true")
        for number, stack_ in enumerate(pay):
            stage.setup(f"item replace entity alice container.{number} with {stack_}")
        server.step(1)
        window, opened = open_window(who)
        if window is None:
            return {"opened": opened}
        alice.send("select_trade", slot=offer)
        result = {"chosen": told(alice.rows()), "clicks": []}
        for slot, button, mode in clicks:
            alice.click(window, slot, button, mode)
            result["clicks"].append(told(alice.rows()))
        result["at once"] = state(who)
        if stay:
            server.step(stay)
            result["window left open"] = [told(alice.rows()), state(who)]
        alice.close(window)
        result["closed"] = told(alice.rows())
        done, follow = 0, {}
        for ticks in after:
            server.step(ticks - done)
            done = ticks
            follow[str(ticks)] = state(who)
        result["after"] = follow
        orbs = [snbt.answer(answer) for answer in server.answers([f"data get entity @e[type=experience_orb,limit=1,sort=nearest] Value"])]
        result["orb"] = orbs
        window, again = open_window(who)
        result["opened again"] = [[len(row[-1]), *row[1:5], row[-1][:len(entries)]] if row[0] == "offers" else row for row in again]
        if window is not None:
            alice.close(window)
        return result

    context.case("sell paper once", lambda: trade(PAPER))
    context.case("sell paper as often as one click allows", lambda: trade(PAPER, pay=("paper 64", "paper 64"), clicks=((2, 0, 1),)))
    context.case("use an offer up", lambda: trade({**PAPER, "maxUses": 2}, pay=("paper 64", "paper 64"), clicks=((2, 0, 0), (2, 0, 0), (2, 0, 0))))
    context.case("pay with too little", lambda: trade(PAPER, pay=("paper 23",)))
    context.case("pay with two stacks", lambda: trade(DEAR, pay=("emerald 64", "book 1")))
    context.case("pay the second price alone", lambda: trade(DEAR, pay=("book 1",)))
    context.case("choose the second offer", lambda: trade(PAPER, CHEAP, pay=("paper 64", "emerald 5"), offer=1, clicks=((2, 0, 0), (2, 0, 1))))
    context.case("take the pay back", lambda: trade(PAPER, clicks=((0, 0, 1),)))
    context.case("right click on the result", lambda: trade(PAPER, clicks=((2, 1, 0),)))
    context.case("throw the result", lambda: trade(PAPER, clicks=((2, 0, 4),)))
    context.case("result to a hotbar slot", lambda: trade(PAPER, clicks=((2, 3, 2),)))
    context.case("rise a level", lambda: trade({**PAPER, "xp": 50}, after=(1, 20, 38, 39, 40, 41, 42, 60, 200)))
    context.case("rise a level with the window open", lambda: trade({**PAPER, "xp": 50}, stay=100, after=(1, 20, 38, 39, 40, 41, 42, 60)))
    context.case("enough for two levels", lambda: trade({**PAPER, "xp": 200}, after=(1, 40, 41, 80, 81, 82, 120, 200)))
    context.case("two trades to the next level", lambda: trade({**PAPER, "xp": 25}, clicks=((2, 0, 0), (2, 0, 0)), after=(1, 39, 40, 41, 60)))
    context.case("from novice", lambda: trade(PAPER, level=1, xp=8, after=(1, 39, 40, 41, 60)))
    context.case("a master trades on", lambda: trade({**PAPER, "xp": 50}, level=5, xp=250, after=(1, 40, 60)))
    context.case("offer without experience for the player", lambda: trade({**PAPER, "rewardExp": 0}))
    context.case("sell paper as a hero", lambda: trade(PAPER, TOOL, pay=("emerald 64",), offer=1, hero=0))

    def restock(uses, sales=0, days=2, station="lectern", start=1900):
        """Follows one villager and reports every change of its offers with the time of day."""
        entries = [{**PAPER, "uses": uses}, {**CHEAP, "uses": 0}]
        who = villager(*entries, station=station, time=start)
        begin, last, changes = server.game_time(), None, []
        for _ in range(days * 240):
            server.step(100)
            now = state(who)
            seen = [now["first"], now["restocks"]]
            if seen != last:
                changes.append({"ticks": (server.game_time() - begin) // 100 * 100, "time": (start + server.game_time() - begin) % 24000 // 100 * 100,
                                "offers": now["first"], "restocks": now["restocks"]})
                last = seen
        return changes
    for uses in (0, 1, 8, 16):
        context.case(f"restock after {uses} of 16", lambda: restock(uses))
    context.case("restock without a workstation", lambda: restock(16, station="", days=1))

    def exhausted(times):
        """Uses the first offer up again as soon as it is filled."""
        who = villager({**PAPER, "uses": 16}, CHEAP, time=1900)
        begin, filled = server.game_time(), []
        for _ in range(3 * 240):
            server.step(100)
            now = state(who)
            if now["first"][0][0] == 0:
                filled.append({"ticks": server.game_time() - begin, "offers": now["first"], "restocks": now["restocks"]})
                if len(filled) == times:
                    break
                stage.setup(f"data modify entity {who} Offers.Recipes[0].uses set value 16")
        return filled
    for number in (1, 2):
        context.case(f"used up after every restock, run {number}", lambda: exhausted(6))
