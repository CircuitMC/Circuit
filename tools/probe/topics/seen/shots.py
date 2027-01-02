# SPDX-License-Identifier: AGPL-3.0-only
"""Arrows, bolts and tridents of players and dispensers on their way, in a wall and in a cow, as Bob sees them. As in
seen/walkers a score gives each packet its tick; 0 is the tick in which the shot appears. A row holds the packets of one tick
in their order: `cow` or `shot`, what was told and, for data, the numbers of the changed fields.
"""
import itertools
import time

from probekit.bare import Bare, Packets, f32, f64, position, unvar, varint

MOVES = {"move_entity_pos": "pos", "move_entity_pos_rot": "pos_rot", "move_entity_rot": "rot", "entity_position_sync": "full", "rotate_head": "head",
         "set_entity_motion": "motion", "damage_event": "damage", "hurt_animation": "hurt", "update_mob_effect": "effect",
         "teleport_entity": "teleport", "update_attributes": "attributes"}


def run(context):
    server = context.server
    packets = Packets(context.reports)
    server.setup("fill 0 -61 0 40 -61 47 stone", "fill 0 -60 30 40 -30 30 stone", "scoreboard objectives add beat dummy",
                 "scoreboard objectives setdisplay sidebar beat",
                 '?setblock 0 -62 -3 repeating_command_block{auto:1b,Command:"scoreboard players add now beat 1"}',
                 "setblock 16 -41 4 stone", "setblock 20 -40 4 dispenser[facing=south]", "setblock 24 -40 4 dispenser[facing=south]")
    alice, bob = (Bare(server, packets, name) for name in ("alice", "bob"))
    server.clients += [alice, bob]
    places = {alice: (16.5, -40.0, 4.5), bob: (12.5, -60.0, 8.5)}
    for player, name in ((alice, "alice"), (bob, "bob")):
        server.setup(f"gamemode creative {name}", f"?tp {name} {' '.join(map(str, places[player]))} 0 0")
        player.send("move_player_pos", f64(*places[player]) + b"\1")
    time.sleep(1)
    sequence = itertools.count(1)
    release = varint(5) + position(0, 0, 0) + b"\0"

    def told(action, seconds):
        """`names` maps the last byte of a UUID to a body that stands already."""
        bob.fence()
        begin = len(bob.rows)
        action()
        time.sleep(seconds)
        bob.fence()
        now, start, names, rows, shots = 0, None, {}, [], 0
        for row, (_, name, fields) in enumerate(bob.rows):
            if name == "set_score" and fields[1:4] == b"now":
                size, rest = unvar(fields[4:])
                now = unvar(rest[size:])[0]
                continue
            if name == "add_entity":
                number, rest = unvar(fields)
                if rest[:15] == bytes(15):
                    names[number] = "cow"
                elif row >= begin:
                    shots += 1
                    names[number] = f"shot {shots}" if shots > 1 else "shot"
                    start = now if start is None else start
                    rows.append([now, names[number] + " add"])
                continue
            if row < begin or start is None:
                continue
            if name == "sound":
                rows.append([now, "sound"])
            elif name == "remove_entities":
                count, rest = unvar(fields)
                for _ in range(count):
                    number, rest = unvar(rest)
                    if number in names:
                        rows.append([now, names[number] + " remove"])
            elif name == "entity_event":
                number = int.from_bytes(fields[:4])
                if number in names:
                    rows.append([now, f"{names[number]} event {fields[4]}"])
            elif name == "set_entity_data" or name in MOVES:
                number, rest = unvar(fields)
                if number in names:
                    rows.append([now, f"{names[number]} " + (MOVES[name] if name in MOVES else f"data {rest.hex()}")])
        return [[tick - start, [what for _, what in group]] for tick, group in itertools.groupby(rows, lambda row: row[0])]

    def drawn(item, pitch, seconds=1.3, ammunition="arrow"):
        def action():
            alice.send("use_item", varint(0) + varint(next(sequence)) + f32(0, pitch))
            time.sleep(seconds)
            alice.send("player_action", release + varint(next(sequence)))
        server.setup(f"item replace entity alice weapon.mainhand with {item}", f"item replace entity alice weapon.offhand with {ammunition} 8")
        time.sleep(.3)
        return action

    def over():
        server.ask("kill @e[type=!player]")
        server.setup(f"?tp alice {' '.join(map(str, places[alice]))} 0 0")
        alice.send("move_player_pos", f64(*places[alice]) + b"\1")
        time.sleep(1.2)

    for name, item, pitch, pull in (("a full draw, far", "bow", -60.0, 1.3), ("a full draw into a wall", "bow", 0.0, 1.3),
                                    ("a short draw", "bow", -60.0, .3), ("a trident, far", "trident", -60.0, .8),
                                    ("a trident into a wall", "trident", 0.0, .8), ("a loyal trident", "trident[enchantments={loyalty:1}]", 0.0, .8)):
        context.case(name, lambda: told(drawn(item, pitch, pull), 5.5))
        over()
    server.setup("item replace entity alice weapon.mainhand with crossbow[charged_projectiles=[{id:\"minecraft:arrow\"}]]")
    time.sleep(.3)
    context.case("a loaded crossbow", lambda: told(lambda: alice.send("use_item", varint(0) + varint(next(sequence)) + f32(0, -60)), 4))
    over()
    for item in ("arrow", "spectral_arrow", 'tipped_arrow[potion_contents={potion:"minecraft:poison"}]'):
        server.setup(f"?item replace block 20 -40 4 container.0 with {item}")
        context.case(f"dispenser shoots {item.partition('[')[0]}", lambda: told(lambda: server.setup("setblock 20 -39 4 redstone_block"), 5.5))
        server.setup("setblock 20 -39 4 air")
        over()
    server.setup("?item replace block 20 -40 4 container.0 with arrow", "?item replace block 24 -40 4 container.0 with snowball")
    context.case("two dispensers at once", lambda: told(lambda: server.setup("fill 20 -39 4 24 -39 4 redstone_block"), 1))
    server.setup("fill 20 -39 4 24 -39 4 air")
    over()
    poison = 'item:{id:"minecraft:tipped_arrow",count:1,components:{"minecraft:potion_contents":{potion:"minecraft:poison"}}}'
    for name, kind, fields, shots in (("an arrow", "arrow", "", 1), ("three arrows", "arrow", "", 3), ("a burning arrow", "arrow", "Fire:100s,", 1),
                                      ("a spectral arrow", "spectral_arrow", "", 1), ("a poisoned arrow", "arrow", poison + ",", 1),
                                      ("a deadly arrow", "arrow", "damage:20d,", 1), ("a trident", "trident", "", 1)):
        server.setup('summon cow 20.5 -60 20.5 {NoAI:1b,NoGravity:1b,UUID:[I;0,0,0,1]}',
                     *(f"summon marker 15.2 -59.3 {20.5 + .2 * n:g}" for n in range(shots)))
        time.sleep(.7)
        context.case(f"{name} in a cow", lambda: told(lambda: server.setup(
            f"?execute at @e[type=marker] run summon {kind} ~ ~ ~ {{{fields}Motion:[1.45d,0.0d,0.0d]}}"), 2.5))
        over()
