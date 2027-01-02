# SPDX-License-Identifier: AGPL-3.0-only
"""Alice runs, lands after falls, dives and swims, and creatures and things fall, while Bob stands by. A row holds every sound
and particle that Bob (or Alice herself) is sent: for particles the place, the spread, the speed, the count and the bytes of
the kind; for sounds the category, the place, volume and pitch.
"""
import struct
import time

from probekit.bare import Bare, Packets, f64, unvar, varint

KINDS = ("zombie", "cow", "chicken", "slime", "horse", "iron_golem", "armor_stand", "item", "oak_boat", "minecart", "villager")
POOL = -57 + 8 / 9


def run(context):
    server = context.server
    packets = Packets(context.reports)
    sounds = context.reports.names("sound_event")
    server.setup("fill -3 -61 -3 40 -61 40 stone", "fill 1 -60 1 9 -58 9 glass", "fill 2 -60 2 8 -58 8 water", "difficulty normal",
                 "fill 12 -61 1 18 -61 7 oak_planks", "setblock 15 -60 20 hay_block", "setblock 18 -60 20 slime_block",
                 "setblock 21 -60 20 white_carpet")
    alice, bob = (Bare(server, packets, name) for name in ("alice", "bob"))
    server.clients += [alice, bob]
    server.setup("?gamemode survival alice", "?gamemode creative bob", "?tp bob 11.5 -60 11.5", "?tp alice 14.5 -60 4.5",
                 "attribute alice max_health base set 1000", "effect give alice instant_health 1 20")
    bob.send("move_player_pos", f64(11.5, -60, 11.5) + b"\1")
    time.sleep(1)

    def told(client, begin):
        rows = []
        for _, name, fields in client.rows[begin:]:
            if name == "level_particles":
                flags, rest = fields[:2], fields[2:]
                x, y, z, dx, dy, dz, speed, count = struct.unpack(">dddffffi", rest[:44])
                rows.append(["particles", flags.hex(), [round(v, 3) for v in (x, y, z)], [round(v, 3) for v in (dx, dy, dz)],
                             round(speed, 3), count, rest[44:].hex()])
            elif name == "level_event":
                rows.append(["event", int.from_bytes(fields[:4])])
            elif name == "sound":
                event, rest = unvar(fields)
                if event:
                    category, rest = unvar(rest)
                    x, y, z, volume, pitch = struct.unpack(">iiiff", rest[:20])
                    rows.append([sounds[event - 1], category, [x / 8, y / 8, z / 8], round(volume, 3), round(pitch, 3)])
        return rows

    def both(action):
        for client in (alice, bob):
            client.fence()
        begin = [len(client.rows) for client in (alice, bob)]
        action()
        for client in (alice, bob):
            client.fence()
        return {client.name: told(client, at) for client, at in zip((alice, bob), begin)}

    def place(x, y, z):
        server.setup(f"?tp alice {x} {y} {z} 0 0")
        alice.fence()
        time.sleep(.2)

    def fall(x, floor, z, height, water=False):
        y, v = floor + height, 0
        while y > floor:
            v = (v - .08) * .98
            if water and y < POOL:
                v = max(v * .8, -.3)
            y = max(y + v, floor)
            alice.send("move_player_pos", f64(x, y, z) + bytes([y == floor and not water]))
            time.sleep(.05)
        time.sleep(.2)

    def run_(sprint, sneak=False):
        alice.send("player_command", varint(alice.entity) + varint(3 if sprint else 4) + varint(0))
        for n in range(20):
            alice.send("move_player_pos", f64(13.5 + .25 * n, -60, 4.5) + b"\1")
            time.sleep(.05)
        alice.send("player_command", varint(alice.entity) + varint(4) + varint(0))

    for name, sprint in (("walks", False), ("sprints", True)):
        place(13.5, -60, 4.5)
        context.case(f"alice {name}", lambda: both(lambda: run_(sprint)))
    for height in (1, 2.5, 3.5, 4.5, 6, 10, 20, 60):
        place(14.5, -60 + height, 4.5)
        context.case(f"alice lands after {height} blocks", lambda: both(lambda: fall(14.5, -60, 4.5, height)))
    for name, x, floor in (("hay", 15.5, -59), ("slime", 18.5, -59), ("carpet", 21.5, -60 + 1 / 16)):
        place(x, floor + 8, 20.5)
        context.case(f"alice lands on {name}", lambda: both(lambda: fall(x, floor, 20.5, 8)))
    for height in (1, 6, 20):
        place(5.5, POOL + height, 5.5)
        context.case(f"alice dives from {height} blocks", lambda: both(lambda: fall(5.5, -60, 5.5, POOL + height + 60, True)))

    def swim():
        alice.send("player_command", varint(alice.entity) + varint(3) + varint(0))
        for n in range(40):
            alice.send("move_player_pos", f64(3 + .12 * n, -59, 5.5) + b"\0")
            time.sleep(.05)
        alice.send("player_command", varint(alice.entity) + varint(4) + varint(0))

    place(3, -59, 5.5)
    context.case("alice swims", lambda: both(swim))
    place(30.5, -60, 30.5)
    for kind in KINDS:
        extra = ',Item:{id:"minecraft:stone",count:1}' if kind == "item" else ""
        for name, x, z in (("lands", 14.5, 4.5), ("splashes", 5.5, 5.5)):
            def drop():
                server.setup(f"?summon {kind} {x} -51.5 {z} {{Silent:0b{extra}}}")
                time.sleep(1.5)
            context.case(f"{kind} {name}", lambda: both(drop))
            server.setup("?tp @e[type=!player] 0.5 -200 0.5", "?kill @e[type=!player]")
            time.sleep(.3)
