# SPDX-License-Identifier: AGPL-3.0-only
"""What a player's client hears of advancements, recipes and rewards, in the order in which it arrives.

Every advancement joins the tree with its own look, so only the names are kept. Recipes are named by what they make, and
the numbers by which the client knows them are left out. A long list is told by its length and its first names.
"""
import json

from probekit.client import simple
from probekit.stage import FLOOR, Stage

LONG = 12


def prepare(context):
    one = lambda score: [f"scoreboard players add @s {score} 1", "tellraw @s \"the function ran\""]
    context.server.pack("tasks", {
        "advancement:t/both.json": {
            "display": {"icon": {"id": "minecraft:stone"}, "title": "Both", "description": "Two criteria", "background": "minecraft:textures/block/stone.png" if context.version.form("text_component") != "snbt" else "minecraft:block/stone",
                        "frame": "challenge"},
            "criteria": {"first": {"trigger": "minecraft:impossible"}, "second": {"trigger": "minecraft:impossible"}},
            "rewards": {"experience": 30, "loot": ["t:stack"], "recipes": ["minecraft:stick"], "function": "t:reward"}},
        "advancement:t/quiet.json": {"parent": "t:both", "criteria": {"first": {"trigger": "minecraft:impossible"}}, "rewards": {"experience": 1}},
        "advancement:t/child.json": {"parent": "t:quiet", "display": {"icon": {"id": "minecraft:dirt"}, "title": "Child", "description": "Hidden", "hidden": True, "announce_to_chat": False, "show_toast": False},
                                     "criteria": {"first": {"trigger": "minecraft:impossible"}}},
        "loot_table:t/stack.json": {"pools": [{"rolls": 1, "entries": [{"type": "minecraft:item", "name": "minecraft:diamond", "functions": [{"function": "minecraft:set_count", "count": 3}]}]}]},
        "function:t/reward.mcfunction": "\n".join(one("done")) + "\n",
        "function:t/all.mcfunction": "advancement grant @s only t:both first\nadvancement grant @s only t:both second\n"})


def run(context):
    server = context.server
    wanted = ("advancements", "recipe_book_add")
    # Stage joins its players with fewer packets; alice hears everything here.
    stage = Stage(context)
    items, sounds = context.reports.names("item"), context.reports.names("sound_event")
    kinds, players = stage.kinds, {}
    server.setup("scoreboard objectives add done dummy")

    def makes(entry):
        text = json.dumps(entry["recipe"]["display"])
        found = entry["recipe"]["display"].get("data", {}).get("result", {})
        while isinstance(found, dict) and "itemId" not in found:
            found = found.get("data") if not isinstance(found.get("data"), int) else {"itemId": found["data"]}
        return items.get(found["itemId"], str(found["itemId"])) if isinstance(found, dict) else text[:120]

    def short(names):
        names = list(names)
        return names if len(names) <= LONG else [len(names), *names[:3]]

    def told(name):
        result = []
        for way, packet, params in players[name].rows():
            if way != "rx":
                continue
            if packet == "advancements":
                progress = {entry["key"]: {one["criterionIdentifier"]: one.get("criterionProgress") is not None for one in entry["value"]} for entry in params["progressMapping"]}
                shown = params.get("showAdvancements", params.get("show"))
                row = {"reset": params["reset"], "joins": short(sorted(entry["key"] for entry in params["advancementMapping"])), "leaves": short(sorted(params["identifiers"])),
                       "progress": progress if len(progress) <= LONG else len(progress)}
                result.append(["advancements", row if shown is None else {**row, "shown": shown}])
            elif packet == "recipe_book_add":
                rows = sorted([makes(entry), entry["flags"] if not isinstance(entry["flags"], dict) else sorted(key for key, on in entry["flags"].items() if on is True)] for entry in params["entries"])
                result.append(["recipes join", {"replace": params["replace"], "recipes": rows if len(rows) <= LONG else [len(rows), *rows[:3]]}])
            elif packet == "recipe_book_remove":
                result.append(["recipes leave", len(params["recipeIds"])])
            elif packet in ("recipe_book_settings", "select_advancement_tab", "experience"):
                result.append([packet, params])
            elif packet == "system_chat":
                result.append(["chat", simple(params["content"])])
            elif packet in ("sound_effect", "entity_sound_effect"):
                sound = params["sound"]
                number = sound.get("soundId", sound.get("data")) if isinstance(sound, dict) else sound
                result.append(["sound", sounds.get(number, json.dumps(sound))])
            elif packet == "spawn_entity":
                result.append(["appears", kinds[params["type"]]])
            elif packet in ("set_slot", "set_player_inventory", "collect", "respawn"):
                result.append([packet] if packet != "set_slot" else [packet, params["windowId"], params["slot"]])
        return result

    def after(*commands, ticks=2, name="alice"):
        for player in players:
            told(player)
        server.setup(*commands)
        server.step(ticks)
        return {player: told(player) for player in players}

    def join(name):
        players[name] = server.join(name, want=wanted)
        server.step(3)
        return told(name)
    context.case("the first join", lambda: join("alice"))
    context.case("another player joins", lambda: join("bob"))
    server.setup(f"tp alice 0.5 {FLOOR} 0.5 0 0", f"tp bob 4.5 {FLOOR} 0.5 0 0", "effect give @a resistance infinite 4 true")
    server.step(5)

    def scenes(suffix):
        context.case(f"a crafting table{suffix}", lambda: after("give alice crafting_table"))
        context.case(f"an iron ingot{suffix}", lambda: after("give alice iron_ingot"))
        context.case(f"an iron helmet put on{suffix}", lambda: after("item replace entity alice armor.head with iron_helmet"))
        context.case(f"one food of many{suffix}", lambda: after("advancement grant alice only husbandry/balanced_diet apple"))
        context.case(f"one visited biome{suffix}", lambda: after("advancement grant alice only adventure/adventuring_time minecraft:desert"))
        context.case(f"a goal{suffix}", lambda: after("advancement grant alice only nether/brew_potion"))
        context.case(f"a challenge{suffix}", lambda: after("advancement grant alice only adventure/sniper_duel"))
        context.case(f"a recipe by command{suffix}", lambda: after("recipe give alice minecraft:cake"))
        context.case(f"that recipe again{suffix}", lambda: after("?recipe give alice minecraft:cake"))
        context.case(f"a recipe taken{suffix}", lambda: after("recipe take alice minecraft:cake"))
        context.case(f"an award taken{suffix}", lambda: after("advancement revoke alice only story/root"))
        context.case(f"everything taken{suffix}", lambda: after("advancement revoke alice everything"))
        context.case(f"the hand empties and fills again{suffix}", lambda: after("clear alice", "give alice crafting_table"))
        context.case(f"everything taken again{suffix}", lambda: after("advancement revoke alice everything", "recipe take alice *", "clear alice"))
    scenes("")
    server.setup("gamerule announceAdvancements false")
    scenes(", unannounced")
    server.setup("gamerule announceAdvancements true")

    def tab(action, name=None):
        for player in players:
            told(player)
        players["alice"].send("advancement_tab", action=action, tabId=name)
        server.step(2)
        return told("alice")
    context.case("open a tab", lambda: tab(0, "minecraft:story/root"))
    context.case("open that tab again", lambda: tab(0, "minecraft:story/root"))
    context.case("open another tab", lambda: tab(0, "t:both"))
    context.case("open what is not a root", lambda: tab(0, "minecraft:story/mine_stone"))
    context.case("open an unknown tab", lambda: tab(0, "minecraft:nope"))
    context.case("close the screen", lambda: tab(1))

    # Rewards of a pack.
    def held():
        answer = lambda command: " ".join(server.ask(command))
        return {"score": answer("scoreboard players get alice done"), "points": answer("experience query alice points"), "levels": answer("experience query alice levels"),
                "diamonds": answer("execute if items entity alice container.* diamond"), "lying": answer("execute if entity @e[type=item]")}

    def reward(*commands, ticks=2):
        return {**after(*commands, ticks=ticks), "holds": held()}
    context.case("the first criterion", lambda: reward("advancement grant alice only t:both first"))
    context.case("the first criterion again", lambda: reward("?advancement grant alice only t:both first"))
    context.case("the second criterion", lambda: reward("advancement grant alice only t:both second"))
    context.case("taken back", lambda: reward("advancement revoke alice only t:both"))
    context.case("both in one tick", lambda: reward("execute as alice run function t:all"))
    context.case("one criterion taken back", lambda: reward("advancement revoke alice only t:both second"))
    fill = [f"item replace entity alice container.{slot} with dirt 64" for slot in range(36)]
    context.case("met again with full hands", lambda: reward(*fill, "advancement grant alice only t:both second"))
    context.case("an award without a look", lambda: reward("advancement grant alice only t:quiet"))
    context.case("a hidden child", lambda: reward("advancement grant alice only t:child"))
    context.case("death", lambda: reward("clear alice", "effect clear alice", "kill alice", ticks=8))

    def rejoin():
        players.pop("alice").quit()
        server.step(3)
        return {"alice": join("alice"), "bob": told("bob"), "holds": held()}
    context.case("a second join", rejoin)
    context.case("the pack leaves", lambda: reward('datapack disable "file/tasks"', ticks=5))
    context.case("the pack returns", lambda: reward('datapack enable "file/tasks"', ticks=5))
    context.case("met after the pack returned", lambda: reward("advancement revoke alice only t:both", "advancement grant alice only t:both"))
