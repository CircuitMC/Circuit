# SPDX-License-Identifier: AGPL-3.0-only
"""Bodies fall into a pool while the clock runs step by step, and bob hears them. A row names the tick, the
speed before and after it and the sounds with their category, place, volume and pitch. Then alice falls
into the pool, as her client tells it.
"""
import re
import struct
import time

from probekit.bare import Bare, Packets, f64, unvar

KINDS = ("item arrow spectral_arrow trident snowball egg ender_pearl tnt falling_block experience_orb oak_boat minecart armor_stand fireball "
         "small_fireball potion splash_potion experience_bottle "
         "allay armadillo axolotl bat bee blaze bogged breeze camel cat cave_spider chicken cod cow creaking creeper dolphin donkey drowned "
         "elder_guardian enderman endermite evoker fox frog ghast giant glow_squid goat guardian hoglin horse husk iron_golem llama "
         "magma_cube mooshroom ocelot panda parrot phantom pig piglin pillager polar_bear pufferfish rabbit ravager salmon sheep "
         "shulker silverfish skeleton slime sniffer snow_golem spider squid stray strider tadpole turtle "
         "vex villager warden witch wither wither_skeleton wolf zoglin zombie happy_ghast").split()
TOP = -58 + 8 / 9


def run(context):
    server = context.server
    packets = Packets(context.reports)
    sounds = context.reports.names("sound_event")
    server.setup("fill -3 -61 -3 20 -61 20 stone", "fill 0 -60 0 8 -58 8 stone", "fill 1 -60 1 7 -58 7 water", "difficulty normal")
    alice, bob = (Bare(server, packets, name) for name in ("alice", "bob"))
    server.clients += [alice, bob]
    server.setup("?gamemode creative alice", "?gamemode creative bob", "?tp bob 4.5 -60 11.5", "?tp alice 11.5 -60 11.5")
    time.sleep(1)

    def heard(client, begin):
        rows = []
        for _, name, fields in client.rows[begin:]:
            if name not in ("sound", "sound_entity"):
                continue
            event, rest = unvar(fields)
            if not event or not re.search("splash|swim|extinguish", sounds[event - 1]):
                continue
            category, rest = unvar(rest)
            if name == "sound":
                x, y, z, volume, pitch = struct.unpack(">iiiff", rest[:20])
                rows.append([sounds[event - 1], category, x / 8, y / 8, z / 8, round(volume, 4), round(pitch, 4)])
            else:
                volume, pitch = struct.unpack(">ff", unvar(rest)[1][:8])
                rows.append([sounds[event - 1], category, "entity", round(volume, 4), round(pitch, 4)])
        return rows

    def speed():
        answer = str(server.ask("data get entity @e[tag=drop,limit=1] Motion"))
        return [round(float(x), 5) for x in re.findall(r"(-?[0-9.]+(?:E-?\d+)?)d", answer)]

    def drop(kind, height, motion, extra, ticks):
        rows = []
        server.setup(f'?summon {kind} 4.5 {TOP + height} 4.5 {{Tags:["drop"],Motion:[{motion[0]}d,{motion[1]}d,0.0d]{extra}}}')
        before = speed()
        for tick in range(1, ticks + 1):
            begin = len(bob.rows)
            server.step()
            bob.fence()
            after = speed()
            told = heard(bob, begin)
            if told:
                rows.append([tick, before, after, told])
            before = after
        server.setup("?tp @e[type=!player] 0.5 -200 0.5", "?kill @e[type=!player]")
        server.step()
        return rows

    server.freeze()
    for name, extra in (("item", ',Item:{id:"minecraft:stone",count:1}'), ("pig", ""), ("arrow", "")):
        for motion in ((0, 0), (0, -.2), (0, -.6), (0, -1), (0, -2), (.5, -.2), (1, 0), (2, -2)):
            context.case(f"{name} at {motion[0]} {motion[1]}", lambda: drop(name, .3, motion, extra, 4))
    known = set(context.reports.names("entity_type").values())
    for kind in KINDS:
        if kind in known:
            extra = {"item": ',Item:{id:"minecraft:stone",count:1}', "falling_block": ',BlockState:{Name:"minecraft:sand"},Time:1'}.get(kind, "")
            context.case(f"{kind} falls", lambda: drop(kind, 1.5, (0, 0), extra, 16))
    for kind in ("zombie", "pig", "arrow", "item", "minecart"):
        extra = ',Item:{id:"minecraft:stone",count:1}' if kind == "item" else ""
        context.case(f"burning {kind} falls", lambda: drop(kind, 1.5, (0, 0), extra + ",Fire:200s", 16))
    server.setup("?tick unfreeze")

    def fall(height, mode="creative"):
        server.setup(f"?gamemode {mode} alice", f"?tp alice 4.5 {TOP + height} 4.5")
        alice.fence()
        time.sleep(.3)
        begin, own = len(bob.rows), len(alice.rows)
        y, v = TOP + height, 0
        while y > -60:
            v = (v - .08) * .98 if y > TOP else max(v * .8 - .02, -.5)
            y = max(y + v, -60)
            alice.send("move_player_pos", f64(4.5, y, 4.5) + bytes([y == -60]))
            time.sleep(.05)
        for n in range(12):
            alice.send("move_player_pos", f64(4.5 + .15 * n, -59, 4.5) + b"\0")
            time.sleep(.05)
        bob.fence()
        alice.fence()
        rows = [["bob", *row] for row in heard(bob, begin)] + [["alice", *row] for row in heard(alice, own)]
        server.setup("?tp alice 11.5 -60 11.5")
        alice.fence()
        time.sleep(.3)
        return rows

    for height in (.2, 1, 3, 6, 10, 20, 40):
        for mode in ("creative", "survival"):
            context.case(f"alice falls {height} in {mode}", lambda: fall(height, mode))
