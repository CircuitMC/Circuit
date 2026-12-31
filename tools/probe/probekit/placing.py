# SPDX-License-Identifier: AGPL-3.0-only
"""What a player's click with a block item puts into the world, scene by scene.

A scene lists the cells around the target (0 0 0), then the click: the clicked cell, its face, where the click hits it
and where the player looks. The target is the clicked cell when the scene puts a replaceable block there, else the cell
beside the clicked face. Each case records the first state that every cell takes after the click and how many of five
items are left. The first state of the clicked cell and of the one beside it is what the server answers at once; block
ticks that follow, such as sand that falls, do not count.
"""
import re

PLAYER = "alice"
TARGET = (8, -40, 8)
FACES = ("down", "up", "north", "south", "west", "east")
STEPS = {"down": (0, -1, 0), "up": (0, 1, 0), "north": (0, 0, -1), "south": (0, 0, 1), "west": (-1, 0, 0), "east": (1, 0, 0)}


def cell(text):
    return tuple(int(number) for number in text.split())


def at(offset):
    return tuple(base + step for base, step in zip(TARGET, offset))


def changed_cells(rows, states):
    """The changed cells, relative to the target, in the order in which the client heard of them."""
    x, y, z = TARGET
    for kind, packet, params in rows:
        if kind != "rx":
            continue
        if packet == "block_change":
            place = params["location"]
            yield (place["x"] - x, place["y"] - y, place["z"] - z), states[params["type"]]
        elif packet == "multi_block_change":
            section = params["chunkCoordinates"]
            for record in params["records"]:
                number = int(record)
                here = number >> 8 & 15, number & 15, number >> 4 & 15
                yield (section["x"] * 16 + here[0] - x, section["y"] * 16 + here[1] - y,
                       section["z"] * 16 + here[2] - z), states[number >> 12]


def run(context):
    server, data = context.server, context.data
    settings = data["defaults"]
    items, states = set(context.reports.names("item").values()), context.reports.states()
    blocks = {state.split("[")[0] for state in states.values()}
    x, y, z = TARGET
    server.setup(f"tick rate {settings['tick_rate']}", f"setblock {x} {y - 1} {z + 3} stone")
    client = server.join(PLAYER)
    server.setup(f"tp {PLAYER} {x + .5} {y} {z + 3.5} 180 0")
    world = {}

    def changes():
        return changed_cells(client.rows(), states)

    def click(item, scene, mode):
        own = settings["blocks"].get(item, item)
        if own.split("[")[0] not in blocks:
            own = "stone"
        cells = {cell(place): state.replace("$own", own).replace("$count", settings["counts"].get(item, "")) for place, state in scene["cells"].items()}
        # The servers choose a side by the view of the last tick, so the look comes well before the click.
        client.look(scene.get("yaw", 180), scene.get("pitch", 30))
        # The scene's order, but stone first: sand needs a floor, water a basin.
        order = sorted(cells.items(), key=lambda c: c[1] != "stone")
        clear = [f"?fill {x - 3} {y - 3} {z - 3} {x + 3} {y + 4} {z + 2} air", "?kill @e[type=!player]"]
        server.setup(f"gamemode {mode} {PLAYER}", *clear, *clear,
                     *("?setblock {} {} {} {}".format(*at(place), state) for place, state in order),
                     f"?clear {PLAYER}", f"item replace entity {PLAYER} hotbar.0 with {item} {settings.get('amounts', {}).get(item, 5)}")
        world.clear()
        world.update(changes())
        clicked, face = cell(scene["click"]), scene["face"]
        middle = tuple(.5 + step / 2 for step in STEPS[face])
        if scene.get("sneak"):
            client.sneak(True)
        client.use_on(*at(clicked), face=FACES.index(face), cursor=scene.get("cursor", middle))
        if scene.get("item"):   # as the client does when its click on the block did nothing
            client.use(scene.get("yaw", 180), scene.get("pitch", 30))
        if scene.get("sneak"):
            client.sneak(False)
        after = {}
        for place, state in changes():
            # The use of the item comes after the answer to the click, which shows the cells as they were.
            if not scene.get("item") or world.get(place, "air") != state:
                after.setdefault(place, state)
        left = re.search(r"Found (\d+) ", " ".join(server.ask(f"clear {PLAYER} {item} 0")))
        return {"cells": {" ".join(map(str, place)): state for place, state in sorted(after.items())
                          if world.get(place, "air") != state},
                "left": int(left.group(1)) if left else 0}

    done = set()
    for case in data["cases"]:
        chosen = [item for name in case["items"] for item in settings["items"].get(name, [name])]
        for item in chosen:
            if item not in items:
                continue
            for name in dict.fromkeys(scene for group in case["scenes"] for scene in settings["groups"].get(group, [group])):
                for mode in case["modes"]:
                    label = f"{item}: {name}" + ("" if mode == "survival" else f", {mode}")
                    needed = {state.split("[")[0] for state in settings["scenes"][name]["cells"].values()} - {"$own"}
                    if label in done or not needed <= blocks:
                        continue
                    done.add(label)
                    context.case(label, lambda: click(item, settings["scenes"][name], mode))
