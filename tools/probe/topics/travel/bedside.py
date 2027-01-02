# SPDX-License-Identifier: AGPL-3.0-only
"""The first place beside the bed holds the block in question, or stands on it. A return to that place means
it is fit, a return to the second place means it was passed over. `height` tells on what part of the
block the player stands. The anchor repeats the blocks that hurt. The last cases leave
only the place above the bed or nothing at all. Seed 1729, one return each.
"""
from probekit.scene import body, load

NETHER = "execute in minecraft:the_nether run "
INSIDE = ("water", "water[level=1]", "water[level=7]", "lava[level=7]", "fire", "soul_fire", "campfire", "campfire[lit=false]", "cactus",
          "sweet_berry_bush[age=3]", "wither_rose", "powder_snow", "cobweb", "honey_block", "soul_sand", "slime_block", "hopper", "cauldron",
          "lava_cauldron", "scaffolding[distance=0]", "snow[layers=1]", "snow[layers=2]", "snow[layers=7]", "snow[layers=8]", "white_carpet",
          "stone_pressure_plate", "oak_trapdoor[open=false]", "oak_trapdoor[open=true]", "oak_fence_gate[open=true]", "oak_fence_gate", "ladder[facing=north]",
          "nether_portal", "end_portal", "chest", "white_bed[part=foot]", "seagrass", "stone_slab[type=bottom,waterlogged=true]",
          "stone_slab[type=bottom]", "stone_slab[type=top]", "farmland", "dirt_path", "azalea", "sculk_sensor", "daylight_detector", "oak_fence", "iron_bars",
          "glass_pane", "flower_pot", "lantern", "end_rod", "candle", "sea_pickle", "turtle_egg", "pointed_dripstone", "lily_pad", "short_grass", "magma_block",
          "glass", "oak_leaves", "stone_button[face=floor]", "oak_door", "cake", "enchanting_table", "anvil", "bell", "brewing_stand", "light", "barrier",
          "structure_void", "bubble_column", "big_dripleaf", "scaffolding[distance=7,bottom=true]", "tripwire", "conduit", "chain", "decorated_pot")
BELOW = ("air", "water", "lava", "magma_block", "cactus", "campfire", "fire", "powder_snow", "cobweb", "honey_block", "soul_sand", "oak_leaves", "glass",
         "stone_slab[type=bottom]", "stone_slab[type=top]", "stone_stairs[facing=north]", "oak_trapdoor[open=false,half=top]", "oak_fence", "ice", "barrier",
         "hopper", "cauldron", "scaffolding[distance=0]", "chest", "farmland", "slime_block", "ladder", "snow[layers=5]", "end_portal", "azalea", "sweet_berry_bush")
HURT = ("water", "lava[level=7]", "fire", "campfire", "cactus", "sweet_berry_bush[age=3]", "wither_rose", "powder_snow", "magma_block", "soul_sand")


def run(context):
    s = context.server
    s.setup("tick rate 100", "setworldspawn 2 -60 2", "fill 0 -61 0 31 -61 31 stone")
    load(s, "the_nether", 0, 0, 31, 31)
    s.setup(NETHER + "fill 8 99 2 24 99 14 stone", "?" + NETHER + "fill 8 100 2 24 106 14 air")
    alice = s.join("alice")
    s.step(3)

    def back(level, y, question=None):
        """The ground is laid anew, the block set without an update, and the player comes back."""
        s.step(2)
        s.setup("kill alice")
        alice.respawn()
        s.step(2)
        here = body(s, "alice", "Pos Dimension Health")
        if question:
            here = [here, s.ask(question)]
        s.setup("effect clear alice", "effect give alice instant_health 1 4 true")
        return here

    def bedroom():
        s.setup("?fill 10 -60 2 22 -54 14 air", "fill 10 -62 2 22 -61 14 stone", "setblock 15 -60 8 red_bed[part=foot,facing=east]",
                "setblock 16 -60 8 red_bed[part=head,facing=east]", "?spawnpoint alice 16 -60 8 90")

    def put(run, x, y, z, block):
        s.setup(f"{run}setblock {x} {y} {z} {block}")

    def inside(block):
        bedroom()
        put("", 16, -60, 7, block)
        return back("overworld", -60, f"execute if block 16 -60 7 {block.partition('[')[0]}")

    def below(block):
        bedroom()
        put("?" if block == "air" else "", 16, -61, 7, block)
        return back("overworld", -60, f"execute if block 16 -61 7 {block.partition('[')[0]}")

    def above(block, height):
        bedroom()
        put("", 16, -60 + height, 7, block)
        return back("overworld", -60)

    for block in INSIDE:
        context.case(f"in {block}", lambda: inside(block))
    for block in BELOW:
        context.case(f"on {block}", lambda: below(block))
    for block in ("stone", "stone_slab[type=top]", "stone_slab[type=bottom]", "water", "lava", "fire", "cobweb", "white_carpet", "oak_trapdoor[half=top]",
                  "powder_snow", "sweet_berry_bush"):
        for height in (1, 2):
            context.case(f"below {block} at {height}", lambda: above(block, height))

    def anchor(block, floor):
        s.setup("?" + NETHER + "fill 10 100 2 22 105 14 air", NETHER + "fill 10 98 2 22 99 14 stone",
                NETHER + "setblock 16 100 8 respawn_anchor[charges=4]", "?" + NETHER + "spawnpoint alice 16 100 8")
        put(NETHER, 16, 99 if floor else 100, 7, block)
        return back("the_nether", 100)
    for block in HURT:
        for floor in (False, True):
            context.case(f"anchor {'on' if floor else 'in'} {block}", lambda: anchor(block, floor))

    def walled(top):
        """Stone fills every place around the bed."""
        bedroom()
        s.setup("fill 13 -60 6 18 -56 10 stone keep", *(f"setblock {x} {y} 8 air" for x in (15, 16) for y in (-59, -58, -57)[:top]))
        return back("overworld", -60)
    for top in (0, 1, 2, 3):
        context.case(f"walled with {top} above", lambda: walled(top))

    def hanging():
        bedroom()
        s.setup("fill 10 -62 2 22 -61 14 air", "setblock 15 -61 8 stone", "setblock 16 -61 8 stone")
        return back("overworld", -60)
    context.case("bed without ground", hanging)

    def forced(block, dy, floor="stone"):
        """A point that the command chose has no bed. Only the cells of the body matter there."""
        bedroom()
        s.setup("?fill 15 -60 8 16 -60 8 air", f"?setblock 16 -61 8 {floor}", f"setblock 16 {-60 + dy} 8 {block}")
        return back("overworld", -60)
    for block in ("water", "lava", "fire", "stone", "glass", "stone_slab[type=bottom]", "white_carpet", "oak_trapdoor[open=true]", "ladder[facing=north]",
                  "oak_fence_gate[open=true]", "stone_pressure_plate", "torch", "short_grass", "cobweb", "powder_snow", "sweet_berry_bush", "wither_rose",
                  "snow[layers=1]", "snow[layers=5]", "oak_sign", "white_banner", "nether_portal", "end_portal", "seagrass", "lily_pad", "light", "oak_door",
                  "bamboo_sapling", "scaffolding[distance=0]", "tripwire", "vine[south=true]", "lever[face=floor]", "redstone_wire", "rail", "flower_pot"):
        for dy in (0, 1):
            context.case(f"forced {block} at {dy}", lambda: forced(block, dy))
    for block in ("water[level=7]", "lava[level=7]", "bubble_column", "kelp", "oak_wall_sign", "oak_hanging_sign", "oak_wall_hanging_sign", "white_wall_banner",
                  "light_weighted_pressure_plate", "stone_slab[type=bottom,waterlogged=true]", "ladder[waterlogged=true]", "cactus", "campfire", "lantern",
                  "chain", "oak_leaves", "soul_fire", "moving_piston", "big_dripleaf", "small_dripleaf", "pointed_dripstone", "turtle_egg", "sea_pickle",
                  "cake", "conduit", "candle", "end_rod", "lightning_rod", "iron_bars", "chorus_flower", "bell", "sculk_sensor", "sculk_vein", "cocoa",
                  "decorated_pot", "skeleton_skull", "azalea", "heavy_core", "tripwire_hook", "amethyst_cluster", "honey_block", "structure_void"):
        context.case(f"forced {block} at 0", lambda: forced(block, 0))
    for floor in ("air", "lava", "water", "magma_block"):
        context.case(f"forced over {floor}", lambda: forced("light", 0, floor))
