# SPDX-License-Identifier: AGPL-3.0-only
"""Shared observations for sealed blocks and vehicles."""
from . import nbt
from .scene import HEARD, WINDOW, data, packets, window
from .stage import trackers

IGLOO = "minecraft:chests/igloo_chest"
WATCH = WINDOW + HEARD + ("block_change", "multi_block_change", "tile_entity_data", "collect", "entity_destroy")


def prepare(context):
    context.server.pack("stage", trackers(credit=("player_generates_container_loot", {"loot_table": IGLOO})))


def contents(s, x=0, y=-60, z=2):
    return data(s.ask(f"data get block {x} {y} {z}"), optional=True)


def occupied(rows, count):
    """Pick real cargo slots. The last 36 slots belong to the customer."""
    return [i for way, packet, p in rows if way == "rx" and packet == "window_items" and p["windowId"]
            for i, stack in enumerate(p["items"][:count]) if stack and stack.get("itemCount")]


def sequences(s, prefix):
    s.setup("save-all flush")
    path = s.world / "data/random_sequences.dat"
    if s.kind != "official" or not path.is_file():
        return None
    return {k: v for k, v in nbt.read(path)["data"]["sequences"].items() if k.startswith(prefix)}


def open_block(context, client, x=0, y=-60, z=2):
    client.use_on(x, y, z, face=2, cursor=(.5, .5, 0))
    rows = client.rows()
    if (win := window(rows)) is not None:
        client.close(win)
        client.request(op="settle")
    return packets(context, rows, WATCH)


def dig(client, x=0, y=-60, z=2):
    for status in (0, 2):
        client.sequence += 1
        client.send("block_dig", status=status, location={"x": x, "y": y, "z": z}, face=2, sequence=client.sequence)
        client.request(op="settle")
        client.server.step(2)
