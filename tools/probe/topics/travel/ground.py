# SPDX-License-Identifier: AGPL-3.0-only
"""Where a search without an exit builds the new frame. Every trial empties the target area
of the Nether first, so the only ground is the one the case puts there. An exit on a floating
platform at y=70 or above, away from the floor, means that the floor was refused. `cover` lies
on grass blocks, `floor` is a layer on stone, and `there` says that the layer was still whole at
the target. `built` are the commands that made the ground, run in the Nether. The scattered slabs
are the same in every run because they are written from a fixed sequence. They give the order of
preference between height, distance, free sides and narrow ground. `height` has no ground at all. Seed 1729.
"""
from random import Random

from probekit.gates import NETHER, bare, frame, through
from probekit.scene import load, passed

COVERS = ("short_grass", "tall_grass[half=lower]", "fern", "dead_bush", "snow[layers=1]", "snow[layers=2]", "snow[layers=8]", "white_carpet",
          "dandelion", "crimson_roots", "warped_fungus", "vine[south=true]", "cobweb", "torch", "rail", "water", "water[level=3]", "lava",
          "lava[level=3]", "fire", "soul_fire", "structure_void", "cave_air", "light[level=3]", "glow_lichen[down=true]", "seagrass",
          "stone_slab[type=bottom]", "stone_pressure_plate", "leaf_litter", "nether_sprouts", "sculk_vein[down=true]", "hanging_roots")
FLOORS = ("stone", "glass", "stone_slab[type=bottom]", "stone_slab[type=top]", "stone_slab[type=double]", "stone_stairs[facing=north]",
          "stone_stairs[facing=north,half=top]", "oak_leaves[persistent=true]", "soul_sand", "farmland", "dirt_path", "honey_block", "slime_block",
          "ice", "magma_block", "mud", "cactus", "oak_fence", "iron_bars", "barrier", "scaffolding[distance=0]", "snow[layers=8]", "snow[layers=7]",
          "chest", "cobweb", "white_carpet", "powder_snow", "bamboo", "pointed_dripstone", "obsidian", "bedrock", "water", "lava", "enchanting_table",
          "azalea", "big_dripleaf", "sweet_berry_bush", "oak_trapdoor[half=top]", "oak_pressure_plate", "oak_sign", "white_banner", "lectern",
          "cake", "composter", "hopper", "anvil", "chorus_plant", "chorus_flower", "sculk_sensor", "turtle_egg", "sea_pickle", "lily_pad", "moss_carpet",
          "piston[extended=true,facing=up]", "end_portal_frame", "respawn_anchor", "dragon_egg", "sculk_shrieker", "decorated_pot", "flower_pot")
START = {"x": (0, 64, 0, "x"), "z": (4, 64, 0, "z")}


def run(context):
    s = context.server
    s.setup("tick rate 100")
    load(s, "the_nether", -32, -32, 31, 31)
    for entry in START.values():
        frame(s, *entry)
    known = set(context.reports.names("block").values())

    def trial(layout, axis="x"):
        bare(s)
        s.setup(*("?" + NETHER + line for line in layout))
        return {"built": layout, **through(s, START[axis])}

    def layer(y, block, layout):
        bare(s)
        top = f"fill -19 {y} -19 19 {y} 19 {block}"
        s.setup(*(NETHER + line for line in layout), f"?{NETHER}{top}")
        there = passed(s.answers([f"execute in minecraft:the_nether if block 0 {y} 0 {block}"])[0])
        return {"there": there, "built": [*layout, top], **through(s, START["x"])}
    for cover in COVERS:
        if cover.partition("[")[0] in known:
            context.case(f"cover {cover}", lambda: layer(41, cover, ["fill -19 40 -19 19 40 19 grass_block"]))
    for floor in FLOORS:
        context.case(f"floor {floor}", lambda: layer(40, floor, ["fill -19 39 -19 19 39 19 stone"]))

    for axis in "xz":
        for deep in (1, 2, 3, 4):
            for wide in (3, 4, 5):
                size = f"5 50 5 {4 + wide} 50 {4 + deep}" if axis == "x" else f"5 50 5 {4 + deep} 50 {4 + wide}"
                context.case(f"strip {wide} along {axis} and {deep} across", lambda: trial([f"fill {size} stone"], axis))
    for room in (2, 3, 4, 5):
        context.case(f"room of {room}", lambda: trial(["fill -19 40 -19 19 40 19 stone", f"fill -19 {41 + room} -19 19 {41 + room} 19 glass",
                                                       f"fill -19 {42 + room} -19 19 {62 + room} 19 stone"]))
    for top in range(119, 128):
        context.case(f"ground at {top}", lambda: trial([f"fill -19 {top} -19 19 {top} 19 stone"]))

    for i in range(40):
        def scattered():
            draw = Random(i)
            layout = []
            for _ in range(draw.choice((3, 6, 12, 24))):
                x, z, y = draw.randint(-18, 14), draw.randint(-18, 14), draw.randint(5, 118)
                layout.append(f"fill {x} {y} {z} {x + draw.randint(1, 5)} {y + draw.choice((0, 0, 3))} {z + draw.randint(0, 5)} stone")
            return trial(layout, "xz"[i % 2])
        context.case(f"scattered {i}", scattered)

    for y in (-60, 0, 40, 69, 70, 71, 110, 118, 119, 120, 126, 127, 128, 200, 314):
        def high():
            frame(s, 8, y, 8)
            bare(s)
            return {"built": [], **through(s, (8, y, 8, "x"))}
        context.case(f"height {y}", high)
    for axis in "xz":
        context.case(f"nothing along {axis}", lambda: trial([], axis))

    def below():
        return trial(["fill -6 60 -6 6 90 6 netherrack", "setblock 0 70 0 chest"])
    context.case("solid block around the target", below)
