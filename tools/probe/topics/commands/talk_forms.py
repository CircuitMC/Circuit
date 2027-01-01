# SPDX-License-Identifier: AGPL-3.0-only
"""One case for every command: each executable path once, under `execute store`, in an order in which most succeed."""
from probekit.syntax import VALUES, paths
from probekit.talk import converse
from probekit.talk import packs as prepare   # noqa: F401

COW = "@e[tag=c,limit=1]"
START = ["~ gamerule sendCommandFeedback true", "~ tp @s 0.5 -60 0.5 0 0", "~ scoreboard objectives add o dummy", "~ scoreboard objectives add t trigger",
         "~ scoreboard players set @s o 4", "~ team add red", "~ team add blue", '~ bossbar add t:a "x"', "~ data merge storage t:a {a:1,l:[1,2,3],s:\"word\",m:{a:3}}",
         "~ summon cow 5 -60 5 {Tags:[\"c\"],NoAI:1b,Silent:1b}", "~ gamemode creative"]
# Commands that end the conversation or answer about the machine, and those with scenes of their own.
SKIP = ("gamerule", "stop", "op", "deop", "transfer", "jfr", "perf", "debug", "place", "test", "reload", "datapack", "kill", "publish", "help")
# Argument texts that differ from the accepted ones of probekit/syntax.py: (command, argument) or (command, literal before, argument).
OTHER = {
    ("data", "block", "path"): "Items[0].id", ("data", "entity", "path"): "Health", ("data", "block", "sourcePath"): "Items[0].id",
    ("data", "entity", "sourcePath"): "Health", ("data", "entity", "target"): COW, ("data", "entity", "source"): COW,
    ("data", "storage", "target"): "t:a", ("data", "storage", "source"): "t:a", ("data", "block", "targetPath"): "CustomName",
    ("data", "entity", "targetPath"): "HandItems", ("data", "storage", "targetPath"): "l", ("data", "value"): "5", ("data", "start"): "0", ("data", "end"): "1", ("function", "name"): "t:macro", ("schedule", "time"): "10",
    ("data", "block", "nbt"): "{Lock:{}}", ("data", "entity", "nbt"): "{Silent:1b}",
    ("execute", "block", "path"): "Items", ("execute", "entity", "path"): "Health", ("execute", "storage", "source"): "t:a",
    ("execute", "entity", "source"): COW, ("execute", "block", "slots"): "container.*", ("execute", "destination"): "9 -60 9",
    ("function", "storage", "source"): "t:a", ("function", "storage", "path"): "m", ("function", "entity", "source"): COW,
    ("item", "block", "slot"): "container.1", ("item", "block", "sourceSlot"): "container.0", ("loot", "block", "slot"): "container.2",
    ("teleport", "destination"): COW, ("damage", "entity"): "@s", ("damage", "target"): COW, ("damage", "cause"): COW,
    ("ride", "target"): COW, ("ride", "vehicle"): "@s", ("spectate", "target"): COW,
    ("ban", "targets"): "bob", ("pardon", "targets"): "bob", ("whitelist", "targets"): "bob", ("ban-ip", "target"): "9.9.9.9",
    ("pardon-ip", "target"): "9.9.9.9", ("kick", "targets"): "bob", ("trigger", "objective"): "t", ("bossbar", "name"): '"Bar"',
    ("scoreboard", "objective"): "o", ("scoreboard", "add", "objective"): "n", ("team", "add", "team"): "green", ("tag", "name"): "word",
    ("experience", "amount"): "5", ("title", "title"): '"Title"', ("summon", "entity"): "pig", ("summon", "nbt"): '{Tags:["s"]}',
    ("return", "value"): "4", ("effect", "amplifier"): "1", ("attribute", "value"): "2", ("particle", "name"): "flame", ("particle", "count"): "0",
    ("setblock", "block"): "dirt", ("fill", "block"): "dirt", ("fill", "filter"): "dirt", ("clone", "filter"): "dirt",
    ("fill", "from"): "1 -60 9", ("fill", "to"): "3 -60 11", ("setblock", "pos"): "12 -60 1", ("worldborder", "distance"): "1000",
    ("locate", "structure"): "stronghold", ("schedule", "function"): "t:one", ("enchant", "enchantment"): "unbreaking",
    ("waypoint", "color"): "red", ("execute", "biome", "pos"): "1 -60 1", ("worldborder", "center", "pos"): "0 0", ("forceload", "from"): "0 0",
    ("forceload", "to"): "16 16", ("forceload", "pos"): "0 0", ("fillbiome", "filter"): "plains", ("scoreboard", "slot"): "sidebar",
    ("scoreboard", "displayautoupdate", "value"): "true", ("team", "color", "value"): "red", ("tellraw", "message"): '"x"',
    ("bossbar", "remove", "id"): "t:b", ("bossbar", "add", "id"): "t:c", ("item", "block", "source"): "1 -60 1",
    ("team", "remove", "team"): "blue", ("scoreboard", "remove", "objective"): "p", ("recipe", "recipe"): "chest",
}
# What makes the next form of a command succeed again.
EACH = {"trigger": lambda text: "scoreboard players enable @s t", "setblock": lambda text: "setblock 12 -60 1 stone",
        "fill": lambda text: "fill 1 -60 9 3 -60 11 stone", "clear": lambda text: "give @s stick 3",
        "clone": lambda text: "fill 9 -60 9 11 -60 11 " + ("dirt" if "masked" in text else "air"),
        "advancement": lambda text: f"advancement {'grant' if 'revoke' in text else 'revoke'} @s everything",
        "recipe": lambda text: f"recipe {'give' if 'take' in text else 'take'} @s *",
        "bossbar": lambda text: 'bossbar add t:b "x"' if "remove" in text else "bossbar remove t:c",
        "team": lambda text: "team add blue" if "remove" in text else "team remove green",
        "scoreboard": lambda text: "scoreboard objectives add p dummy" if "objectives remove" in text else "scoreboard objectives remove n",
        "effect": lambda text: "effect give @s speed 9" if "clear" in text else "effect clear @s"}
CHESTS = ["~ setblock 1 -60 1 air", '~ setblock 1 -60 1 chest{Items:[{Slot:0b,id:"stick",count:3}]}', "~ setblock 2 -60 2 air", "~ setblock 2 -60 2 chest"]
# Replies with a random draw, a duration or a moment, and a random height: see tests/view/command_exchange.hpp.
LOOSE = {"random": "*", "spreadplayers": "*", "schedule": "@", "save-all": "*", "tick": "*", "time": ">", "locate": "*", "seed": "*"}
BEFORE = {"execute": ["~ gamemode creative"], "enchant": ["~ item replace entity @s weapon with diamond_pickaxe"],
          "item": ["~ item replace entity @s weapon with stick 2"], "pardon": ["~ ban bob"], "pardon-ip": ["~ ban-ip 9.9.9.9"],
          "spectate": ["~ gamemode spectator"], "trigger": ["~ scoreboard players enable @s t"]}
AFTER = {"spectate": ["~ gamemode creative"], "defaultgamemode": ["~ defaultgamemode survival"], "worldborder": ["~ worldborder set 59999968"],
         "save-off": ["~ save-on"], "teleport": ["~ tp @s 0.5 -60 0.5 0 0"], "spreadplayers": ["~ tp @s 0.5 -60 0.5 0 0"],
         "whitelist": ["~ whitelist off"], "ride": ["~ ride @s dismount", f"~ ride {COW} dismount"], "forceload": ["~ forceload remove all"],
         "clone": ["~ fill 9 -60 9 11 -60 11 air"], "data": ["~ data merge storage t:a {a:1,l:[1,2,3],m:{a:3}}"], "effect": ["~ effect clear @s"],
         "difficulty": ["~ difficulty normal"], "summon": ["~ tp @e[tag=s] 0 -400 0", "~ tp @e[type=pig] 0 -400 0", ". 2"], "rotate": ["~ rotate @s 0 0"]}


def value(path, at):
    command, name = path[0][0], path[at][0]
    for word in [part for part, parser in reversed(path[1:at]) if parser is None]:
        if (command, word, name) in OTHER:
            return OTHER[command, word, name]
    return OTHER.get((command, name), VALUES.get(name))


def run(context):
    cases = [{"name": "start", "lines": START}]
    found = paths(context.reports.commands(), SKIP)
    for command, forms in sorted(found.items(), key=lambda item: (item[0] == "scoreboard", item[0])):
        lines = [*CHESTS, *BEFORE.get(command, ())]
        for path in forms:
            text = " ".join(name if parser is None else value(path, at) for at, (name, parser) in enumerate(path))
            if command in EACH:
                lines.append("~ " + EACH[command](text))
            lines.append(f"{LOOSE.get(command, '>')} {text}")
        cases.append({"name": command, "lines": [*lines, *AFTER.get(command, ())]})
    converse(context, cases)
