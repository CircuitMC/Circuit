# SPDX-License-Identifier: AGPL-3.0-only
"""Alice walks along a strip of each kind of block, a quarter of a block per move, and bob hears her.
Then a command block pushes one creature of each kind along planks. A row lists the sounds in order with
their category, place, volume and pitch. On planks a creature without a step sound of its own plays
`block.wood.step`.
"""
import struct
import time

from probekit import Unsupported
from probekit.bare import Bare, Packets, f64, unvar, varint

# One block of each group of sounds, and the shapes that are not a full cube.
FLOORS = ("stone grass_block gravel sand oak_planks iron_block gold_block glass white_wool snow_block ladder anvil slime_block honey_block "
          "lily_pad bamboo_block wet_sponge sponge sweet_berry_bush soul_sand soul_soil basalt netherrack nether_bricks nether_wart_block warped_nylium "
          "crimson_planks bone_block netherite_block ancient_debris lodestone chain nether_gold_ore nether_quartz_ore gilded_blackstone candle "
          "amethyst_block calcite tuff pointed_dripstone dripstone_block copper_block azalea_leaves flowering_azalea moss_block "
          "moss_carpet big_dripleaf rooted_dirt hanging_roots powder_snow sculk sculk_sensor sculk_catalyst sculk_shrieker deepslate "
          "deepslate_bricks deepslate_tiles polished_deepslate ochre_froglight mud mud_bricks packed_mud muddy_mangrove_roots mangrove_roots scaffolding "
          "cherry_planks cherry_leaves bamboo_planks suspicious_sand suspicious_gravel decorated_pot coral_block tube_coral_block "
          "tuff_bricks polished_tuff copper_grate copper_bulb heavy_core cobweb resin_block resin_bricks pale_moss_block "
          "creaking_heart spawner trial_spawner vault farmland dirt_path magma_block ice obsidian bedrock hay_block stone_slab oak_stairs "
          "soul_fire").split()
ON_TOP = ("white_carpet snow[layers=1] snow[layers=3] snow[layers=8] moss_carpet pale_moss_carpet stone_pressure_plate rail redstone_wire short_grass "
          "torch lily_pad water water[level=7] lava scaffolding candle sea_pickle powder_snow pink_petals leaf_litter sculk_vein cobweb").split()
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
    known = {state.split("[")[0] for state in context.reports.states().values()}
    server.setup("fill -3 -61 -3 40 -61 20 stone", "difficulty normal",
                 '?setblock 0 -62 -3 repeating_command_block{auto:1b,Command:"execute as @e[tag=pushed] run data merge entity @s {Motion:[0.25d,-0.1d,0.0d],Rotation:[-90f,0f]}"}')
    alice, bob = (Bare(server, packets, name) for name in ("alice", "bob"))
    server.clients += [alice, bob]
    server.setup("?tp bob 8.5 -60 12.5", "?gamemode creative bob", "?gamemode creative alice", "?effect give alice fire_resistance infinite")
    bob.send("move_player_pos", f64(8.5, -60, 12.6) + b"\1")

    def heard(begin):
        rows = []
        for _, name, fields in bob.rows[begin:]:
            if name in ("sound", "sound_entity"):
                event, rest = unvar(fields)
                if not event:
                    continue
                category, rest = unvar(rest)
                x, y, z, volume, pitch = struct.unpack(">iiiff", rest[:20])
                rows.append([sounds[event - 1], category, x / 8, y / 8, z / 8, round(volume, 4), round(pitch, 4)])
        return rows

    def at(x, y, z=2.5, ground=1):
        alice.send("move_player_pos", f64(x, y, z) + bytes([ground]))

    def walk(y=-60, count=32, ground=1, before=(), step=.25, rise=0):
        server.setup("?tp alice 0.5 -60 2.5", *["?" + line for line in before])
        at(.5, y)
        time.sleep(.4)
        begin = len(bob.rows)
        for n in range(count):
            at(.5 + step * (n + 1), y + rise * (n + 1), ground=ground)
            time.sleep(.05)
        time.sleep(.15)
        bob.fence()
        return heard(begin)

    for block in FLOORS:
        if block not in known:
            continue
        server.setup(f"?fill 0 -61 2 9 -61 2 {block}")
        context.case(f"on {block}", walk)
    server.setup("?fill 0 -61 2 9 -61 2 stone")
    for block in ON_TOP:
        if block.split("[")[0] not in known:
            continue
        server.setup(f"?fill 0 -60 2 9 -60 2 {block}")
        context.case(f"in {block} over stone", walk)
    server.setup("?fill 0 -61 2 9 -61 2 white_wool", "?fill 0 -60 2 9 -60 2 white_carpet")
    context.case("carpet over wool", walk)
    server.setup("?fill 0 -61 2 9 -61 2 stone", "?fill 0 -60 2 9 -59 2 water")
    context.case("in deep water", walk)
    server.setup("?fill 0 -60 2 9 -59 2 air", "?fill 0 -60 1 0 -55 1 stone", "?fill 0 -60 2 0 -55 2 ladder[facing=south]")
    context.case("up a ladder", lambda: walk(step=0, rise=.15, ground=0))
    server.setup("?fill 0 -60 1 0 -55 2 air")
    context.case("in the air", lambda: walk(y=-58, ground=0))
    context.case("just above", lambda: walk(y=-59.9))

    sneak = (lambda on: alice.send("player_input", b"\x20" if on else b"\0")) if context.version.can("test_blocks") else (
        lambda on: alice.send("player_command", varint(alice.entity) + varint(0 if on else 1) + varint(0)))

    def sneaking():
        sneak(True)
        time.sleep(.2)
        rows = walk()
        sneak(False)
        return rows

    context.case("sneaking", sneaking)
    context.case("survival", lambda: walk(before=["gamemode survival alice"]))
    context.case("spectator", lambda: walk(before=["gamemode spectator alice"]))
    def hurts():
        server.setup("?gamemode survival alice", "?effect give alice regeneration infinite 9 true", "?effect give alice saturation infinite 9 true")
        begin = len(bob.rows)
        for _ in range(60):
            server.ask("damage alice 1 minecraft:generic")
            time.sleep(.6)
        bob.fence()
        return heard(begin)

    context.case("sixty wounds", hurts)

    def carried():
        begin = len(bob.rows)
        for n in range(8):
            server.ask(f"tp alice {n}.5 -60 2.5")
        bob.fence()
        return heard(begin)

    context.case("by command", carried)

    server.setup("?gamemode spectator alice", "?fill 0 -61 2 40 -61 2 oak_planks")
    at(8.5, -50)
    for kind in CREATURES:
        begin = len(bob.rows)
        try:
            server.setup(f'?summon {kind} 0.5 -60 2.5 {{Tags:["pushed"],Invulnerable:1b}}')
        except Unsupported:
            continue
        time.sleep(3)
        bob.fence()
        rows = heard(begin)
        server.ask("tp @e[type=!player] 0.5 -200 0.5", "kill @e[type=!player]")
        time.sleep(.3)
        context.case(f"{kind} pushed", lambda: rows)
