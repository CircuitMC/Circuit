# SPDX-License-Identifier: AGPL-3.0-only
"""A command block pushes one creature of each kind along planks, and bob hears it. A row lists the sounds in
order with their category, place, volume and pitch. On planks a creature without a step sound of its own plays
`block.wood.step`.
"""
import struct
import time

from probekit.bare import Bare, Packets, f64, unvar

CREATURES = ("allay armadillo axolotl bat bee blaze bogged breeze camel cat cave_spider chicken cod cow creaking creeper dolphin donkey drowned "
             "elder_guardian enderman endermite evoker fox frog ghast giant glow_squid goat guardian hoglin horse husk illusioner iron_golem llama "
             "magma_cube mooshroom mule ocelot panda parrot phantom pig piglin piglin_brute pillager polar_bear pufferfish rabbit ravager salmon sheep "
             "shulker silverfish skeleton skeleton_horse slime sniffer snow_golem spider squid stray strider tadpole trader_llama tropical_fish turtle "
             "vex villager vindicator wandering_trader warden witch wither wither_skeleton wolf zoglin zombie zombie_horse zombie_villager "
             "zombified_piglin happy_ghast armor_stand").split()


def run(context):
    server = context.server
    packets = Packets(context.reports)
    sounds = context.reports.names("sound_event")
    server.setup("fill -3 -61 -3 40 -61 20 stone", "fill 0 -61 2 40 -61 2 oak_planks", "difficulty normal",
                 '?setblock 0 -62 -3 repeating_command_block{auto:1b,Command:"execute as @e[tag=pushed] run data merge entity @s {Motion:[0.25d,-0.1d,0.0d],Rotation:[-90f,0f]}"}')
    bob = Bare(server, packets, "bob")
    server.clients.append(bob)
    server.setup("?gamemode creative bob", "?tp bob 8.5 -60 12.5")
    bob.send("move_player_pos", f64(8.5, -60, 12.6) + b"\1")

    def heard(begin):
        rows = []
        for _, name, fields in bob.rows[begin:]:
            if name not in ("sound", "sound_entity"):
                continue
            event, rest = unvar(fields)
            if not event:
                continue
            category, rest = unvar(rest)
            if name == "sound":
                x, y, z, volume, pitch = struct.unpack(">iiiff", rest[:20])
                rows.append([sounds[event - 1], category, x / 8, y / 8, z / 8, round(volume, 4), round(pitch, 4)])
            else:
                volume, pitch = struct.unpack(">ff", unvar(rest)[1][:8])
                rows.append([sounds[event - 1], category, "entity", round(volume, 4), round(pitch, 4)])
        return rows

    def pushed(kind, extra):
        begin = len(bob.rows)
        server.setup(f'?summon {kind} 0.5 -60 2.5 {{Tags:["pushed"],Invulnerable:1b{extra}}}')
        time.sleep(2.5)
        bob.fence()
        rows = heard(begin)
        server.setup("?tp @e[type=!player] 0.5 -200 0.5", "?kill @e[type=!player]")
        time.sleep(.2)
        return rows

    known = set(context.reports.names("entity_type").values())
    for kind in CREATURES:
        if kind not in known:
            continue
        for name, extra in (("", ""), ("young ", ",Age:-10000,IsBaby:1b")):
            context.case(f"{name}{kind}", lambda: pushed(kind, extra))
