# SPDX-License-Identifier: AGPL-3.0-only
"""Creatures of many kinds fall from several heights onto planks while Bob stands by. A row holds the particles and the sounds
that Bob is sent, apart from the voices of the creatures; for particles the place, the spread, the speed, the count and the
bytes of the kind; for sounds the category, the place, volume and pitch.
"""
import struct
import time

from probekit.bare import Bare, Packets, f64, unvar

HEIGHTS = (3.3, 4.5, 6.5, 9.5, 13.5)
KINDS = ("cow", "zombie", "armor_stand", "horse")
MORE = ("donkey", "llama", "camel", "pig", "sheep", "wolf", "goat", "frog", "turtle", "villager", "creeper", "skeleton", "spider", "enderman",
        "witch", "pillager", "ravager", "iron_golem", "snow_golem", "slime", "silverfish", "piglin", "hoglin", "warden", "fox", "rabbit", "armadillo",
        "cat", "parrot", "bee", "allay", "blaze", "strider", "panda", "polar_bear", "mooshroom", "zombie_horse", "wandering_trader")


def run(context):
    server = context.server
    packets = Packets(context.reports)
    sounds = context.reports.names("sound_event")
    server.setup("fill -3 -61 -3 40 -61 40 stone", "fill 12 -61 1 18 -61 7 oak_planks", "difficulty normal", "time set 18000",
                 "gamerule doMobSpawning false")
    bob = Bare(server, packets, "bob")
    server.clients.append(bob)
    server.setup("?gamemode creative bob", "?tp bob 11.5 -60 11.5")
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

    def drop(kind, height):
        bob.fence()
        begin = len(bob.rows)
        server.setup(f"?summon {kind} 14.5 {height - 60} 4.5")
        time.sleep(1.4)
        bob.fence()
        rows = [row for row in told(bob, begin) if row[0] == "particles" or row[0].startswith("block.") or
                any(word in row[0] for word in ("fall", "land", "hurt", "death"))]
        server.setup("?tp @e[type=!player] 0.5 -200 0.5", "?kill @e[type=!player]")
        time.sleep(.2)
        return rows

    for kind, heights in [("horse", (.6, 1.2, 1.7, 2.4))] + [(kind, HEIGHTS) for kind in KINDS] + [(kind, (9.5,)) for kind in MORE]:
        for height in heights:
            context.case(f"{kind} falls {height}", lambda: drop(kind, height))
