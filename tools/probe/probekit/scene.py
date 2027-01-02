# SPDX-License-Identifier: AGPL-3.0-only
"""Read a frozen scene. Keep packet order, omit chat markers and resolve registry numbers."""
import struct

from . import UNREAD, ProbeError, Unsupported, snbt
from .clicking import HEARD, text_of, told
from .client import simple
from .placing import TARGET, changed_cells
from .server import REFUSED

MOVES = ("rel_entity_move", "entity_move_look", "entity_look", "entity_teleport", "entity_head_rotation",
         "entity_velocity", "sync_entity_position", "move_minecart", "vehicle_move", "move_vehicle")
RIDING = MOVES + ("set_passengers", "entity_destroy", "spawn_entity", "entity_metadata", "attach_entity",
                  "entity_equipment", "entity_status", "position", "respawn", "game_state_change", "death_combat_event")
WINDOW = ("open_window", "close_window", "window_items", "set_slot", "set_cursor_item", "set_player_inventory")
BODY = "Pos Motion Rotation PortalCooldown"


def check(lines):
    for line in lines:
        if REFUSED in line:
            raise ProbeError(line)
    return lines


def passed(lines):
    for line in check(lines):
        if line.startswith("Test passed"):
            return True
        if line.startswith("Test failed"):
            return False
    raise ProbeError(f"no conditional result in {lines!r}")


def data(lines, optional=False):
    for line in check(lines):
        try:
            value = snbt.answer([line])
        except (ValueError, IndexError) as error:
            raise ProbeError(f"bad data reply {line[:100]}") from error
        if value is not None:
            return value
    if optional and any(line.startswith(("No entity", "No player", "Found no elements", "The target block",
                                         "That position is not loaded")) for line in lines):
        return None
    raise ProbeError(f"no data result in {lines!r}")


def fields(server, target, paths, *, optional=False, level=None):
    prefix = f"execute in minecraft:{level} run " if level else ""
    commands = [f"{prefix}data get {target} {path}" for path in paths.split()]
    answers = server.answers(commands, asking=True)
    return {key: data(answer, optional or index > 0)
            for index, (key, answer) in enumerate(zip(paths.split(), answers, strict=True))}


def body(server, who, paths=BODY, **options):
    return fields(server, f"entity {who}", paths, **options)


def entities(lines):
    """An empty selector can be silent. A malformed data reply cannot stand for an empty world."""
    rows = [data([line]) for line in check(lines) if "entity data: " in line]
    if lines and not rows and not any(line.startswith("No entity") for line in lines):
        raise ProbeError(f"unrecognized entity list {lines[:1]}")
    return rows


def drops(server):
    return entities(server.ask("execute as @e[type=item] run data get entity @s Item"))


def samples(server, ticks, read):
    """State before the first step and after every step. Omit identical successors. Circuit builds
    a scene in the next tick, so its first state can be missing; `compare` then leaves it out."""
    result = []
    for t in range(ticks + 1):
        if t:
            server.step()
        try:
            now = read(t)
        except Unsupported as gap:
            if t or not ticks or server.kind != "circuit" or not server.LATER.search(str(gap)):
                raise
            now = UNREAD
        if not result or now != result[-1][1]:
            result.append([t, now])
    return result


def packets(context, rows, keep):
    """The numeric ids of live entities join a spawn to later packets in the same recording."""
    result = []
    for kind, packet, params in rows:
        if kind == "status" and packet in ("error", "throw", "uncaught"):
            raise ProbeError(str(params))
        if kind != "rx" or packet not in keep:
            continue
        if packet in HEARD:
            result.append([packet, told(params, packet, context.reports.names("sound_event")),
                           {key: params[key] for key in ("x", "y", "z", "entityId", "location") if key in params}])
        elif packet in ("block_change", "multi_block_change"):
            for offset, state in changed_cells([(kind, packet, params)], context.reports.states()):
                result.append(["block", [a + b for a, b in zip(TARGET, offset)], state])
        elif packet in ("system_chat", "action_bar"):
            result.append([packet, text_of(params.get("content", params.get("text")))])
        elif packet == "spawn_entity":
            result.append([packet, params["entityId"], context.reports.names("entity_type")[params["type"]],
                           *[params[key] for key in "xyz"]])
        elif packet == "open_window":
            result.append([packet, context.reports.names("menu")[params["inventoryType"]], params["windowId"]])
        elif packet == "trade_list":
            offers = simple(params)
            items = context.reports.names("item")
            for offer in offers["trades"]:
                for field in ("inputItem1", "inputItem2", "outputItem"):
                    stack = offer.get(field)
                    if stack and stack.get("itemCount", stack.get("count")):
                        key = "itemId" if "itemId" in stack else "id"
                        stack[key] = items[stack[key]]
            result.append([packet, offers])
        elif packet == "statistics":
            kinds = context.reports.names("stat_type")
            items = context.reports.names("item")
            result.append([packet, [[kinds[e["categoryId"]], items[e["statisticId"]], e["value"]]
                                    for e in params["entries"] if kinds[e["categoryId"]] in ("used", "broken")]])
        elif packet in WINDOW:
            def stack(item):
                if item and item.get("itemCount"):
                    return [items[item["itemId"]], item["itemCount"], simple(item.get("components", []))]
                return None
            items = context.reports.names("item")
            if packet == "close_window":
                result.append([packet, params.get("windowId")])
            elif packet == "window_items":
                result.append([packet, {str(i): stack(item) for i, item in enumerate(params["items"]) if item and item.get("itemCount")},
                               stack(params.get("carriedItem")), params["windowId"]])
            else:
                result.append([packet, params.get("slot", params.get("slotId")), stack(params.get("item", params.get("contents"))),
                               params.get("windowId")])
        else:
            result.append([packet, simple(params)])
    return result


def window(rows):
    return next((p["windowId"] for way, name, p in rows if way == "rx" and name == "open_window"), None)


def vehicle(client, x, y, z, yaw=0, pitch=0, paddle=False):
    """Use the recorded wire layout, independent of the client's packet spellings."""
    def send(key, payload):
        client.request(op="raw", hex=client.server.version.name("vehicle_packet", key) + payload.hex())
    send("input", b"\x01")
    if paddle:
        send("paddle", b"\x01\x01")
    send("move", struct.pack(">dddff?", x, y, z, yaw, pitch, False))
    client.request(op="settle")


def shift(client, down):
    """Presses or lets go of the shift key, in both forms that clients have used."""
    client.sneak(down)
    client.request(op="raw", hex=client.server.version.name("vehicle_packet", "input") + ("20" if down else "00"))
    client.request(op="settle")


def dismount(client):
    shift(client, True)
    client.server.step()
    shift(client, False)


def load(server, level, x, z, east=None, south=None):
    east, south = east if east is not None else x, south if south is not None else z
    command = f"execute in minecraft:{level}"
    server.setup(f"?{command} run forceload add {x} {z} {east} {south}")
    checks = [f"{command} if loaded {i * 16} 64 {j * 16}"
              for i in range(x >> 4, (east >> 4) + 1) for j in range(z >> 4, (south >> 4) + 1)]
    for _ in range(200):
        # Any tick will do for an answer: nothing of the scene runs yet.
        if all(passed(row) for row in server.answers(checks)):
            return
    raise ProbeError(f"{level} at {x} {z} did not load")


def portal(x, y, z, level="overworld", size=3):
    """A square opening in the X/Y plane. Build the entire frame before lighting it."""
    command = f"execute in minecraft:{level} run"
    return [f"?{command} fill {x - 1} {y - 1} {z} {x + size} {y + size} {z} obsidian",
            f"{command} fill {x} {y} {z} {x + size - 1} {y + size - 1} {z} air",
            f"{command} setblock {x} {y} {z} fire"]


def restart(server):
    """Keep the world, including its game rules. No old client survives the stop."""
    server.stop()
    if server.kind == "circuit":
        server.operator = None
    server.start()
    server.freeze()
    server.setup("tick rate 100")
