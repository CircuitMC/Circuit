# SPDX-License-Identifier: AGPL-3.0-only
"""A viewer stands in column 0 0 and asks for a view distance. Then a lamp is put in the middle
of every column around. The map has one line for each z and one letter for each x: "L" where the
lamp came with a light update of its column, "b" where it came without one, "." where no
lamp was told.
"""
import struct
import time

from probekit.bare import Bare, Packets, text, unvar


def run(context):
    server = context.server
    bob = Bare(server, Packets(context.reports), "bob")
    server.clients.append(bob)
    server.setup("gamemode creative bob", "tp bob 8.5 -60 8.5")
    time.sleep(2)

    def signed(fields):
        value, rest = unvar(fields)
        return value - (1 << 32) if value >= 1 << 31 else value, rest

    def chart(distance):
        bob.send("client_information", text("en_us") + bytes([distance, 0, 1, 127, 1, 0, 1, 0]))
        time.sleep(6)
        bob.fence()
        reach = distance + 2
        columns = range(-reach, reach + 1)
        begin = len(bob.rows)
        server.setup(*(f"?setblock {16 * x + 8} -60 {16 * z + 8} glowstone" for z in columns for x in columns))
        time.sleep(2)
        bob.fence()
        lamps, lights = set(), set()
        for state, name, fields in bob.rows[begin:]:
            if name == "light_update":
                x, fields = signed(fields)
                z, fields = signed(fields)
                lights.add((x, z))
            elif name == "block_update":
                place = struct.unpack(">q", fields[:8])[0]
                z = ((place >> 12 & 0x3ffffff) ^ 0x2000000) - 0x2000000
                lamps.add((place >> 42, z >> 4))
        rows = ["".join("L" if (x, z) in lights and (x, z) in lamps else "b" if (x, z) in lamps else "l" if (x, z) in lights
                        else "." for x in columns) for z in columns]
        server.setup(*(f"?setblock {16 * x + 8} -60 {16 * z + 8} air" for z in columns for x in columns))
        time.sleep(2)
        return rows

    for distance in (2, 3, 4, 5, 6, 7, 8):
        context.case(f"view distance {distance}", lambda: chart(distance))
