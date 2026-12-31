# SPDX-License-Identifier: AGPL-3.0-only
"""What a player's click on a block does, with the bare hand or with an item: blocks, items, menus, sounds, entities.

The clicked block stands on a floor, with stone behind it (north) and the player three blocks to the south. A case
records the first state every cell takes after the click, what the player carries then, the menu that opens, the text
shown to the player, the sounds and effects heard by the player and by a spectator beside (what the player's client is
expected to play by itself reaches only others) and the entities that appear. The data of the clicked block is a case
of its own. The click comes from a client that predicts nothing and never sends the use of the item in the air
that follows a click without effect.
"""
import json
import re

from .client import simple
from .placing import FACES, STEPS, at, cell, changed_cells
from .probes import capture

PLAYER, WITNESS = "alice", "bob"
TARGET = (8, -40, 8)
HEARD = ("sound_effect", "entity_sound_effect", "world_event", "block_action")


def block_name(state):
    return re.split(r"[\[{]", state)[0]


def blocks_of(settings, names, blocks):
    """The states a case names: a group, a block, or '*' for every block without a case of its own."""
    for name in names:
        if name == "*":
            yield from sorted(blocks - set(settings["excluded"]))
        elif name in settings["groups"]:
            yield from blocks_of(settings, settings["groups"][name], blocks)
        else:
            yield name


def cases_of(data, blocks, items):
    """(label, state, item, case) of every click that the version's blocks and items allow, each once."""
    settings, done = data["defaults"], set()
    for case in data["cases"]:
        for item in (one for name in case["items"] for one in settings["kinds"].get(name, [name])):
            if item != "hand" and re.split(r"[\[ ]", settings["items"].get(item, item))[0] not in items:
                continue
            for state in blocks_of(settings, case["blocks"], blocks):
                if block_name(state) not in blocks:
                    continue
                label = ", ".join([f"{item} on {state}", *(f"{key} {case[key]}" for key in ("mode", "face") if key in case),
                                   *(["sneaking"] if case.get("sneak") else []), *([case["note"]] if "note" in case else [])])
                if label not in done:
                    done.add(label)
                    yield label, state, item, case


def scene_of(settings, state, case):
    """The cells around the clicked block and the clicked block as the scene's commands name it."""
    name = block_name(state)
    floor = next((below for below, group in settings["floors"].items() if name in group), "stone")
    cells = {(0, 0, -1): "stone"} | {(dx, -1, dz): "stone" for dx in (-1, 0, 1) for dz in (-1, 0, 1)}
    cells[0, -1, 0] = floor
    cells |= {cell(place): other for place, other in settings["with"].get(state, settings["with"].get(name, {})).items()}
    cells |= {cell(place): other for place, other in case.get("cells", {}).items()}
    return cells, settings["states"].get(state, state)


def told(params, packet, sounds):
    """One of the packets HEARD in a line: a sound's name, category, volume and pitch, or an effect's number and data."""
    if packet == "block_action":
        return f"action {params['byte1']} {params['byte2']}"
    if packet == "world_event":
        return f"event {params['effectId']} {params['data']}"
    sound = params.get("sound", params.get("soundId"))
    if isinstance(sound, dict):
        sound = sound.get("soundId", sound.get("data"))
    name = sounds.get(sound - 1 if isinstance(sound, int) and "soundId" in params else sound, sound)
    return f"{name} {params['soundCategory']} {params['volume']:.4g} {params['pitch']:.4g}"


def text_of(value):
    """The key of a translated message, or its text."""
    value = simple(value)
    if isinstance(value, str) and value.startswith("{"):
        value = json.loads(value)
    if isinstance(value, dict):
        return value.get("translate") or value.get("text") or ""
    return str(value)


def run(context):
    server, data = context.server, context.data
    settings = data["defaults"]
    states, reports = context.reports.states(), context.reports
    blocks = {state.split("[")[0] for state in states.values()}
    items, menus, sounds, kinds = (reports.names(name) for name in ("item", "menu", "sound_event", "entity_type"))
    x, y, z = TARGET
    server.setup(f"tick rate {settings['tick_rate']}", f"setblock {x} {y - 1} {z + 3} stone")
    client = server.join(PLAYER)
    if settings.get("operator"):
        server.setup(f"op {PLAYER}")
    server.setup(f"tp {PLAYER} {x + .5} {y} {z + 3.5} 180 30")
    client.look(180, 30)
    witness = server.join(WITNESS)
    server.setup(f"gamemode spectator {WITNESS}", f"tp {WITNESS} {x + .5} {y + 1} {z + 5.5} 180 30")
    world = {}

    def heard(params, packet):
        return told(params, packet, sounds)

    def click(state, item, case, parts):
        cells, own = scene_of(settings, state, case)
        fill = f"?fill {x - 3} {y - 2} {z - 3} {x + 3} {y + 4} {z + 2} air"
        server.setup(f"gamemode {case.get('mode', 'survival')} {PLAYER}", fill, "?kill @e[type=!player]", fill, "?kill @e[type=!player]")
        client.rows()   # a cell that is emptied and set in one tick is not told
        server.setup(*("?setblock {} {} {} {}".format(*at(place), other) for place, other in cells.items() if place < (0, 0, 0)),
                     f"?setblock {x} {y} {z} {own}",
                     *("?setblock {} {} {} {}".format(*at(place), other) for place, other in cells.items() if place > (0, 0, 0)),
                     f"?clear {PLAYER}")
        if item != "hand":
            server.setup(f"item replace entity {PLAYER} hotbar.0 with {settings['items'].get(item, item)}")
        guest = case.get("guest")   # where the bystander is instead: "<mode> <dx> <dy> <dz>"
        if guest:
            mode, *place = guest.split()
            gx, gy, gz = at(tuple(map(int, place)))
            server.setup(f"gamemode {mode} {WITNESS}", f"tp {WITNESS} {gx + .5} {gy} {gz + .5}")
        for summoned in case.get("summon", []):
            kind, *place = summoned.split()   # "<kind> <dx> <dy> <dz> [data]"
            sx, sy, sz = at(tuple(map(int, place[:3])))
            server.setup(" ".join([f"?summon {kind} {sx + .5} {sy} {sz + .5}", *place[3:]]))
        if "difficulty" in case:
            server.setup(f"?difficulty {case['difficulty']}")
        if case.get("hungry"):
            server.setup(f"effect give {PLAYER} hunger 60 255")
            server.sprint(settings["hunger_ticks"])
            server.setup(f"effect clear {PLAYER}")
        rows = client.rows()
        witness.rows()
        world.clear()
        world.update(changed_cells(rows, states))
        if world.get((0, 0, 0), "air") == "air":
            return {"scene": "the block does not stand"}
        face = case.get("face", "south")
        cursor = case.get("cursor", tuple(.5 + step / 2 for step in STEPS[face]))
        if case.get("sneak"):
            client.sneak(True)
        if "dig" in case:
            mined = dict(zip("xyz", at(cell(case["dig"]))))
            rows = []
            for status in (0, 2) if case.get("mode", "survival") == "survival" else (0,):
                client.sequence += 1
                client.send("block_dig", status=status, location=mined, face=1, sequence=client.sequence)
                rows += client.rows()
                if status == 0:
                    server.sprint(settings["dig_ticks"])
            rows += client.rows()
        else:
            client.use_on(x, y, z, face=FACES.index(face), cursor=cursor)
            rows = client.rows()
        if case.get("sneak"):
            client.sneak(False)
        value, after = {}, {}
        for place, now in changed_cells(rows, states):
            if max(map(abs, place)) <= settings["around"]:
                after.setdefault(place, now)
        value["cells"] = {" ".join(map(str, place)): now for place, now in sorted(after.items()) if world.get(place, "air") != now}
        for kind, packet, params in rows:
            if kind != "rx":
                continue
            if packet == "open_window":
                value["menu"] = menus[params["inventoryType"]]
                client.close(params["windowId"])
            elif packet in ("open_sign_entity", "open_book"):
                value["menu"] = packet
            elif packet in HEARD:
                value.setdefault("heard", []).append(heard(params, packet))
            elif packet == "spawn_entity":
                value.setdefault("entities", []).append(kinds[params["type"]])
            elif packet in ("system_chat", "action_bar"):
                text = text_of(params.get("content", params.get("text")))
                if not text.startswith("chat.type.advancement"):   # the player makes each one once
                    value.setdefault("shown", []).append(text)
            elif packet == "update_health" and params["food"] != 20:
                value["food"] = params["food"]
        value["witness"] = [heard(params, packet) for kind, packet, params in witness.rows() if kind == "rx" and packet in HEARD]
        for key in ("heard", "witness", "entities"):
            if key in value:
                value[key].sort()
        client.rows()
        if guest:
            server.setup(f"gamemode spectator {WITNESS}", f"tp {WITNESS} {x + .5} {y + 1} {z + 5.5} 180 30")
        if "difficulty" in case:
            server.setup("?difficulty peaceful", "?kill @e[type=!player]")
        parts["carried"] = capture(lambda: answer(server.ask(f"data get entity {PLAYER} Inventory")))
        parts["data"] = capture(lambda: answer(server.ask(f"data get block {x} {y} {z}")))
        parts["drops"] = capture(lambda: sorted(map(answer, server.ask(
            f"execute as @e[type=item,x={x},y={y},z={z},distance=..8] run data get entity @s Item"))))
        server.setup(f"?effect clear {PLAYER}", f"effect give {PLAYER} saturation 1 9", f"tp {PLAYER} {x + .5} {y} {z + 3.5} 180 30")
        return value

    for label, state, item, case in cases_of(data, blocks, set(items.values())):
        parts = {}
        context.case(label, lambda: click(state, item, case, parts))
        for part, read in parts.items():
            context.case(f"{label}: {part}", read)


def answer(line):
    """The data in an answer, or the answer."""
    text = line if isinstance(line, str) else " ".join(line)
    return text.split(" data: ", 1)[1] if " data: " in text else re.sub(r"-?\d+, -?\d+, -?\d+", "there", text)
