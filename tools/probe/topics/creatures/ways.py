# SPDX-License-Identifier: AGPL-3.0-only
"""Runs tries of tests/fixtures/behavior/navigation.txt again, each in several copies far apart from each other.

An answer lists, per copy, whether the try succeeds, the farthest x, the lowest y and the greatest z of the creature
relative to the scene, and for "reach" the tick in which it came near. A course adds position and motion in every tick.
"""
import re
from pathlib import Path

from probekit import snbt

SOURCE = Path(__file__).resolve().parents[4] / "tests/fixtures/behavior/navigation.txt"
APART, HEIGHT = 64, 0
SCORES = ("x", "y", "z", "far", "low", "side", "reached", "age")


def script():
    bodies, scenes, tries, scene = {}, {}, [], None
    for line in SOURCE.read_text(encoding="utf-8").splitlines():
        word, _, rest = line.partition(" ")
        if word in ("", "#"):
            continue
        if word == "body":
            name, kind, rest = rest.split(" ", 2)
            data, target, target_data = re.fullmatch(r"(\{.*\}) (\S+) (\{.*\})", rest).groups()
            bodies[name] = (kind, data, target, target_data)
        elif word == "scene":
            scene = scenes[rest] = {"build": [], "later": []}
        elif word == "way":
            numbers = [float(number) for number in rest.split()]
            scene["from"], scene["to"] = numbers[:3], numbers[3:]
        elif word == "after":
            when, _, command = rest.partition(" ")
            scene["later"].append((int(when), command))
        elif word == "try":
            tries.append(rest.split())
        else:
            scene["build"].append(line)
    return bodies, scenes, tries


def prepare(context):
    per_tick = [f"execute store result score @s w{axis} run data get entity @s Pos[{number}] 1000" for number, axis in enumerate("xyz")]
    per_tick += ["scoreboard players add @s wage 1", "scoreboard players operation @s wfar > @s wx", "scoreboard players operation @s wlow < @s wy",
                 "scoreboard players operation @s wside > @s wz",
                 "$execute unless score @s wreached matches 1.. if score @s wx matches $(x1)..$(x2) if score @s wy matches $(y1)..$(y2) "
                 "run scoreboard players operation @s wreached = @s wage"]
    context.server.pack("ways", {
        "function:ways/tick.mcfunction": "execute as @e[tag=walker] run function ways:track with storage ways:s near\n",
        "function:ways/track.mcfunction": "\n".join(per_tick) + "\n",
        "function_tag:minecraft/tick.json": {"values": ["ways:tick"]}})


def run(context):
    server, settings = context.server, context.data["defaults"]
    copies = settings["copies"]
    bodies, scenes, tries = script()
    server.setup("tick rate 1000", *(f"scoreboard objectives add w{name} dummy" for name in SCORES))
    corners = [(8, HEIGHT, 8 + APART * number) for number in range(copies)]

    def shifted(command, corner):
        words = command.split(" ")
        count = 6 if words[0] == "fill" else 3
        for number in range(count):
            words[1 + number] = str(int(words[1 + number]) + corner[number % 3])
        return " ".join(words)

    def placed(data, corner):
        return re.sub(r"\[I;(-?\d+),(-?\d+),(-?\d+)\]", lambda m: "[I;" + ",".join(
            str(int(m.group(1 + number)) + corner[number]) for number in range(3)) + "]", data)

    def strong(data):
        """The file has invulnerable targets. No creature hunts those, so the targets get the health they once had."""
        data = re.sub(r"Invulnerable:1b,?", "", data)
        if "Health:" in data:
            return data
        return data[:-1] + ("," if len(data) > 2 else "") + 'attributes:[{id:"minecraft:max_health",base:1024}],Health:1024f}'

    def attempt(stage, body, ticks, question, a, b, course):
        body, _, flag = body.partition("@")
        kind, data, target, target_data = bodies[body]
        scene = scenes[stage]
        at = lambda point, corner: " ".join(f"{point[number] + corner[number]:.4f}".rstrip("0").rstrip(".") for number in range(3))
        near = (a - 2.2 + 8, a + 2.2 + 8, b - 2.2 + HEIGHT, b + 2.2 + HEIGHT) if question == "reach" else (9000, 9001, 9000, 9001)
        server.setup("?kill @e[type=!player]", f"?difficulty {flag if flag in ('easy', 'hard') else 'normal'}",
                     f"time set {13000 if flag == 'night' else 18000}", "?scoreboard players reset *",
                     "?data modify storage ways:s near set value {" + ",".join(f"{key}:{round(value * 1000)}" for key, value in zip(("x1", "x2", "y1", "y2"), near)) + "}")
        for corner in corners:
            x, y, z = corner
            server.setup(*(f"?fill {x - 8} {low} {z - 8} {x + 36} {low + 9} {z + 24} air" for low in range(y - 20, y + 30, 10)))
            server.setup(*("?" + shifted(command, corner) for command in scene["build"]))
        server.step(3)
        server.setup("?kill @e[type=!player]")
        server.step(1)
        for number, corner in enumerate(corners):
            if target != "-":
                server.setup(f"summon {target} {at(scene['to'], corner)} {strong(placed(target_data, corner))[:-1]}" +
                             ("," if len(target_data) > 2 else "") + f'Tags:["target","t{number}"]}}')
            server.setup(f"summon {kind} {at(scene['from'], corner)} {strong(placed(data, corner))[:-1]},Tags:[\"walker\",\"w{number}\"]}}")
        server.setup("scoreboard players set @e[tag=walker] wfar -100000000", "scoreboard players set @e[tag=walker] wside -100000000",
                     "scoreboard players set @e[tag=walker] wlow 100000000", "scoreboard players set @e[tag=walker] wage 0")
        done, paths = 0, [[] for _ in corners]

        def advance(goal):
            nonlocal done
            while done < goal:
                ticks_ = 1 if course else goal - done
                server.step(ticks_)
                done += ticks_
                if course:
                    found = server.answers([f"data get entity @e[tag=w{number},limit=1] {field}" for number in range(3) for field in ("Pos", "Motion")], asking=True)
                    for number in range(3):
                        place, motion = (snbt.answer(found[2 * number + part]) for part in (0, 1))
                        if place:
                            paths[number].append([round(place[axis] - corners[number][axis], 3) for axis in range(3)] + [round(one, 3) for one in motion])
        for when, command in sorted(scene["later"], key=lambda entry: entry[0]):
            advance(min(when, ticks))
            for number, corner in enumerate(corners):
                if command.startswith("target "):
                    server.setup(f"tp @e[tag=t{number}] {at([float(one) for one in command.split()[1:4]], corner)}")
                else:
                    server.setup("?" + shifted(command, corner))
        advance(ticks)
        result = []
        for number, corner in enumerate(corners):
            values = {}
            for name in ("far", "low", "side", "reached"):
                found = re.search(r"has (-?\d+) \[", " ".join(server.ask(f"scoreboard players get @e[tag=w{number},limit=1] w{name}")))
                values[name] = int(found.group(1)) if found else None
            if values["far"] is None:
                result.append(["gone"])
                continue
            far, low, side = values["far"] / 1000 - corner[0], values["low"] / 1000 - corner[1], values["side"] / 1000 - corner[2]
            answer = {"far": far > a, "low": low < a, "reach": bool(values["reached"]), "route": far > b}[question]
            word = "no" if not answer else "yes" if question != "route" else "ring" if side > a else "direct"
            result.append([word, round(far, 2), round(low, 2), round(side, 2), values["reached"]])
        return {"copies": result, **({"courses": [path for path in paths if path]} if course else {})}

    for words in tries:
        stage, body, ticks, question, *rest = words
        numbers = 2 if question in ("route", "reach") else 1
        a, b = float(rest[0]), float(rest[1]) if numbers == 2 else 0
        answers = rest[numbers:numbers + 2]
        course = f"{stage} {body}" in settings["courses"]
        if "?" in answers or course:
            context.case(f"{stage} {body}", lambda: attempt(stage, body, int(ticks), question, a, b, course))

    # A husk on bottom slabs before layers of snow on a full block; two layers are a rise of five eighths.
    for layers in (1, 2, 3, 4):
        scenes["snow"] = {"build": ["fill 0 -1 0 14 -1 2 stone", "fill 1 0 1 6 0 1 stone_slab[type=bottom]", "fill 7 0 1 13 0 1 stone",
                                    f"fill 7 1 1 13 1 1 snow[layers={layers}]", "fill 0 0 0 13 4 0 stone", "fill 0 0 2 13 4 2 stone",
                                    "fill 0 0 1 0 4 1 stone", "fill 14 0 0 14 4 2 stone"], "later": [], "from": [2.5, .5, 1.5], "to": [12.5, 1.125, 1.5]}
        context.case(f"from slabs onto snow of {layers} layers husk", lambda: attempt("snow", "husk", 160, "far", 9.4, 0, True))
