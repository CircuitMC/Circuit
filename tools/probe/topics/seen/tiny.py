# SPDX-License-Identifier: AGPL-3.0-only
"""Alice watches a display that commands move by very short ways from a place she knows, in one step or in several.
"""
import time

from probekit.bare import Bare, Packets, f64, unvar

MOVES = ("move_entity_pos", "move_entity_pos_rot", "move_entity_rot", "entity_position_sync")


def run(context):
    server = context.server
    packets = Packets(context.reports)
    server.setup("fill 0 -61 0 47 -61 40 stone")
    alice = Bare(server, packets, "alice")
    server.clients.append(alice)
    server.setup("gamemode creative alice", "?tp alice 24.5 -60 20.5")
    alice.send("move_player_pos", f64(24.5, -60, 20.5) + b"\1")
    server.setup("?summon item_display 20.0 -59.0 16.0 {UUID:[I;0,0,0,3]}")
    time.sleep(1)
    alice.fence()
    number = next(unvar(fields)[0] for _, name, fields in alice.rows if name == "add_entity" and unvar(fields)[1][:16] == bytes(15) + b"\3")

    def told(*commands):
        # From far away, so that the place itself is told and not one a little beside it.
        for x in (21.0, 20.0):
            server.setup(f"?tp @e[type=item_display] {x} -59.0 16.0 0 0")
            time.sleep(.1)
        time.sleep(.2)
        alice.fence()
        begin = len(alice.rows)
        for command in commands:
            server.setup(command)
            time.sleep(.12)
        alice.fence()
        return [[name, unvar(fields)[1].hex()] for _, name, fields in alice.rows[begin:] if name in MOVES and unvar(fields)[0] == number]

    def way(x, y=0, z=0):
        # Every 60 ticks a body tells any way, so a way is long enough only when it is told each time.
        return all(any(any(bytes.fromhex(fields)[:6]) for name, fields in
                       told(f"?tp @e[type=item_display] {20 + x:.6f} {-59 + y:.6f} {16 + z:.6f} 0 0")) for _ in range(3))

    # The bounds of the shortest way that is told, in millionths of a block.
    low, high = 200, 6000
    while high - low > 2:
        middle = (low + high) // 2
        low, high = (low, middle) if way(middle / 1e6) else (middle, high)
    context.case("shortest way", lambda: {"silent": low, "told": high})
    context.case("way along three axes", lambda: {n: way(n / 1e6, n / 1e6, n / 1e6) for n in (1580, 1590, 1600, 1610)})
    context.case("five steps of 0.001", lambda: told(*(f"?tp @e[type=item_display] {20 + n / 1000:.3f} -59.0 16.0 0 0" for n in range(1, 6))))
    context.case("turned on a short way", lambda: told("?tp @e[type=item_display] 20.002 -59.0 16.0 90 0"))
