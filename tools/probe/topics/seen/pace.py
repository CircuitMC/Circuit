# SPDX-License-Identifier: AGPL-3.0-only
"""Alice watches a minecart that rolls over powered rails, a cow at rest and a rising display at other speeds of the world.
A score gives each packet its tick (seen/walkers). `distances` are the ticks between two moves of a body, `longest` is the
longest way in one of them in 1/4096 blocks, `ticks` the number of ticks that were seen.
"""
import itertools
import time
from collections import Counter

from probekit.bare import Bare, Packets, f64, unvar

MOVES = ("move_entity_pos", "move_entity_pos_rot", "entity_position_sync")


def run(context):
    server = context.server
    packets = Packets(context.reports)
    server.setup("fill 0 -61 0 47 -61 40 stone", "fill 4 -61 12 46 -61 12 redstone_block", "fill 4 -60 12 46 -60 12 powered_rail[shape=east_west]",
                 "scoreboard objectives add beat dummy", "scoreboard objectives setdisplay sidebar beat",
                 '?setblock 0 -62 -3 repeating_command_block{auto:1b,Command:"scoreboard players add now beat 1"}',
                 '?setblock 1 -62 -3 repeating_command_block{auto:1b,Command:"execute as @e[type=item_display] at @s run tp @s ~ ~0.01 ~"}')
    alice = Bare(server, packets, "alice")
    server.clients.append(alice)
    server.setup("gamemode creative alice", "?tp alice 24.5 -60 20.5")
    alice.send("move_player_pos", f64(24.5, -60, 20.5) + b"\1")

    def watch(name, before, seconds, after="tick rate 20"):
        begin = len(alice.rows)
        server.setup("?summon minecart 5.5 -59.9375 12.5 {Motion:[0.3d,0.0d,0.0d],UUID:[I;0,0,0,1]}",
                     "?summon cow 24.5 -60 16.5 {NoAI:1b,UUID:[I;0,0,0,2]}", "?summon item_display 20.5 -59 16.5 {UUID:[I;0,0,0,3]}", before)
        time.sleep(seconds)
        server.setup(after)
        alice.fence()
        now, seen, told, longest, numbers = None, [], {}, Counter(), {}
        for _, what, fields in alice.rows[begin:]:
            if what == "set_score" and fields[1:4] == b"now":
                size, rest = unvar(fields[4:])
                now = unvar(rest[size:])[0]
                seen.append(now)
            elif what == "add_entity":
                number, rest = unvar(fields)
                if rest[:15] == bytes(15):
                    numbers[number] = {1: "minecart", 2: "cow", 3: "item_display"}[rest[15]]
            elif what in MOVES and now is not None:
                number, rest = unvar(fields)
                if number in numbers:
                    told.setdefault(numbers[number], []).append(now)
                    if what != "entity_position_sync":
                        way = max(abs(int.from_bytes(rest[i:i + 2], signed=True)) for i in (0, 2, 4))
                        longest[numbers[number]] = max(longest[numbers[number]], way)
        context.case(name, lambda: {"ticks": now - seen[0], "every tick told": len(set(seen)) == now - seen[0] + 1, "bodies": {
            body: {"moves": len(ticks), "distances": Counter(b - a for a, b in itertools.pairwise(ticks)).most_common(4), "longest": longest[body]}
            for body, ticks in sorted(told.items())}})
        server.ask("kill @e[type=!player]")
        time.sleep(1.4)

    watch("20 ticks a second", "tick rate 20", 7)
    watch("5 ticks a second", "tick rate 5", 28)
    watch("100 ticks a second", "tick rate 100", 1.4)
    watch("a sprint of 140 ticks", "tick sprint 140", 3)
    watch("a sprint of 3,000 ticks", "tick sprint 3000", 8)
