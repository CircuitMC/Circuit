# SPDX-License-Identifier: AGPL-3.0-only
"""Alice throws things from a pillar and a dispenser shoots them, Bob watches. As in seen/walkers a score gives each packet
its tick; 0 is the tick in which the body appears. The ways are random, so a row holds the names of the packets only. `kept`
is the share of its first speed along the ground that a body still has at the first motion told later.
"""
import itertools
import math
import time

from probekit.bare import Bare, Packets, f32, f64, unvar, varint

SEEN = {"move_entity_pos", "move_entity_pos_rot", "move_entity_rot", "entity_position_sync", "rotate_head", "teleport_entity", "set_entity_motion",
        "set_entity_data", "entity_event", "projectile_power", "remove_entities"}
SHORT = {"move_entity_pos": "pos", "move_entity_pos_rot": "pos_rot", "move_entity_rot": "rot", "entity_position_sync": "full",
         "set_entity_motion": "motion", "set_entity_data": "data", "add_entity": "add", "remove_entities": "remove"}
THROWN = ("snowball", "egg", "ender_pearl", "experience_bottle", "splash_potion", "wind_charge", "fishing_rod")
SHOT = ("snowball", "egg", "experience_bottle", "splash_potion", "wind_charge", "fire_charge", "arrow", "firework_rocket", "stone")
SUMMONED = ("shulker_bullet", "wither_skull", "dragon_fireball", "breeze_wind_charge", "small_fireball", "ominous_item_spawner", "evoker_fangs")


def run(context):
    server = context.server
    packets = Packets(context.reports)
    server.setup("fill 0 -61 0 40 -61 47 stone", "scoreboard objectives add beat dummy", "scoreboard objectives setdisplay sidebar beat",
                 '?setblock 0 -62 -3 repeating_command_block{auto:1b,Command:"scoreboard players add now beat 1"}',
                 "setblock 16 -41 4 stone", "setblock 20 -40 4 dispenser[facing=south]")
    alice, bob = (Bare(server, packets, name) for name in ("alice", "bob"))
    server.clients += [alice, bob]
    places = {alice: (16.5, -40.0, 4.5), bob: (12.5, -60.0, 8.5)}
    for player, name in ((alice, "alice"), (bob, "bob")):
        server.setup(f"gamemode creative {name}", f"?tp {name} {' '.join(map(str, places[player]))} 0 0")
        player.send("move_player_pos", f64(*places[player]) + b"\1")
    time.sleep(1)
    sequence = itertools.count(1)

    def told(action, seconds=1.8):
        bob.fence()
        begin = len(bob.rows)
        action()
        time.sleep(seconds)
        bob.fence()
        now, start, number, rows, speeds = 0, 0, None, [], []
        for row, (_, name, fields) in enumerate(bob.rows):
            if name == "set_score" and fields[1:4] == b"now":
                size, rest = unvar(fields[4:])
                now = unvar(rest[size:])[0]
            elif row < begin:
                continue
            elif name == "add_entity" and number is None:
                number, start = unvar(fields)[0], now
                rows.append([0, "add"])
                # UUID, type, place, three angles and the data stand before the speed.
                speeds.append(unvar(unvar(unvar(fields)[1][16:])[1][27:])[1])
            elif number is not None and name in SEEN:
                if name == "remove_entities":
                    if varint(number) not in fields[1:]:
                        continue
                elif name == "entity_event":
                    if int.from_bytes(fields[:4]) != number:
                        continue
                elif unvar(fields)[0] != number:
                    continue
                if name == "set_entity_motion" and now > start:
                    speeds.append(unvar(fields)[1])
                rows.append([now - start, SHORT.get(name, name)])
        result = {"packets": [[tick, " ".join(name for _, name in group)] for tick, group in itertools.groupby(rows, lambda row: row[0])]}
        first, later = ([math.hypot(*(int.from_bytes(speed[i:i + 2], signed=True) for i in (0, 4))) for speed in row] for row in (speeds[:1], speeds[1:2]))
        if first and later and first[0] > 1000:
            result["kept"] = round(later[0] / first[0], 2)
        return result

    for item in THROWN:
        server.setup(f"item replace entity alice weapon.mainhand with {item}")
        time.sleep(.3)
        for pitch in (0.0, -60.0) if item != "fishing_rod" else (-60.0,):
            context.case(f"alice throws {item} at {pitch:g} degrees",
                         lambda: told(lambda: alice.send("use_item", varint(0) + varint(next(sequence)) + f32(0, pitch))))
            server.ask("kill @e[type=!player]")
            server.setup(f"?tp alice {' '.join(map(str, places[alice]))} 0 0")
            alice.send("move_player_pos", f64(*places[alice]) + b"\1")
            time.sleep(1.2)
    for item in SHOT:
        server.setup(f"?item replace block 20 -40 4 container.0 with {item}")
        context.case(f"dispenser shoots {item}", lambda: told(lambda: server.setup("setblock 20 -39 4 redstone_block")))
        server.setup("setblock 20 -39 4 air")
        server.ask("kill @e[type=!player]")
        time.sleep(.5)
    for kind in SUMMONED:
        context.case(f"summoned {kind}", lambda: told(lambda: server.setup(f"?summon {kind} 16.5 -50 8.5 {{Motion:[0.1d,0.3d,0.0d]}}")))
        server.ask("kill @e[type=!player]")
        time.sleep(.5)
