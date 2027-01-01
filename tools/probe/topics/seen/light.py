# SPDX-License-Identifier: AGPL-3.0-only
"""A viewer with a view distance of 2 stands in column 0. A lamp is put and taken in the
middle and on the far edge of the columns 0 to 5, then a roof in the same places. Every
row is a light update with its column and the numbers of its sections (sky, block, empty
sky, empty block), a whole column, or a block change.
"""
import struct
import time

from probekit.bare import Bare, Packets, unvar


def run(context):
    server = context.server
    bob = Bare(server, Packets(context.reports), "bob")
    server.clients.append(bob)
    server.setup("gamemode creative bob", "tp bob 8.5 -60 8.5")
    time.sleep(2)

    def sections(fields):
        count, fields = unvar(fields)
        words = struct.unpack(f">{count}Q", fields[:8 * count])
        return [64 * i + bit for i, word in enumerate(words) for bit in range(64) if word >> bit & 1], fields[8 * count:]

    def signed(fields):
        value, rest = unvar(fields)
        return value - (1 << 32) if value >= 1 << 31 else value, rest

    def read(begin):
        rows = []
        for state, name, fields in bob.rows[begin:]:
            if name == "light_update":
                x, fields = signed(fields)
                z, fields = signed(fields)
                masks = []
                for _ in range(4):
                    mask, fields = sections(fields)
                    masks.append(mask)
                rows.append(["light", x, z, *masks])
            elif name == "level_chunk_with_light":
                rows.append(["column", *struct.unpack(">ii", fields[:8])])
            elif name in ("block_update", "section_blocks_update"):
                rows.append(["block"])
        return rows

    def change(command):
        begin = len(bob.rows)
        server.setup("?" + command)
        time.sleep(.4)
        bob.fence()
        return read(begin)

    for z in (8, 40):
        for column in range(6):
            for x in (8, 15):
                at = f"{column * 16 + x} -60 {z}"
                context.case(f"lamp {at}", lambda: change(f"setblock {at} glowstone"))
                context.case(f"no lamp {at}", lambda: change(f"setblock {at} air"))
    for column in range(6):
        low, high = column * 16 + 4, column * 16 + 12
        context.case(f"roof over column {column}", lambda: change(f"fill {low} -40 4 {high} -40 12 stone"))
        context.case(f"no roof over column {column}", lambda: change(f"fill {low} -40 4 {high} -40 12 air"))
    server.setup("tp bob 40.5 -60 8.5")
    time.sleep(2)
    context.case("after a walk, lamp 8 -60 8", lambda: change("setblock 8 -60 8 glowstone"))
    context.case("after a walk, lamp 40 -60 8", lambda: change("setblock 40 -60 8 glowstone"))
