# SPDX-License-Identifier: AGPL-3.0-only
"""What the cap of a huge mushroom replaces, with the tag of the game, without that tag and with an empty one.

A filter in `pack.mcmeta` hides a file of the packs below. A column of one block stands two blocks beside the stem; the
row lists the heights at which the cap has taken its place in one of six mushrooms.
"""
import json

from probekit.stage import FLOOR

TAG = "replaceable_by_mushrooms"
BLOCKS = ("cobweb", "stone", "dirt", "glass", "tinted_glass", "oak_leaves", "water", "lava", "glowstone", "moss_block", "stone_slab", "oak_fence", "oak_log", "snow_block", "ice", "slime_block",
          "brown_mushroom_block", "mushroom_stem", "barrier", "light", "structure_void", "chest", "soul_sand", "dirt_path", "azalea", "moss_carpet", "scaffolding", "bamboo_block", "farmland")


def prepare(context):
    meta = {"pack": {"pack_format": context.version.pack_formats["data"], "description": "hidden"},
            "filter": {"block": [{"namespace": "minecraft", "path": f"tags/block/{TAG}\\.json"}]}}
    context.server.pack("hidden", {"pack.mcmeta": json.dumps(meta)})
    context.server.pack("empty", {f"block_tag:minecraft/{TAG}.json": {"replace": True, "values": []}})


def run(context):
    server = context.server
    server.setup('datapack disable "file/hidden"', 'datapack disable "file/empty"')

    def cap(kind, block):
        found = []
        for _ in range(6):
            server.setup(f"?fill -6 {FLOOR} -6 6 {FLOOR + 15} 6 air", f"fill -6 {FLOOR - 1} -6 6 {FLOOR - 1} 6 podzol", f"?fill 2 {FLOOR + 1} 0 2 {FLOOR + 14} 0 {block}")
            if "Placed" not in " ".join(server.ask(f"place feature minecraft:huge_{kind}_mushroom 0 {FLOOR} 0")):
                found.append("does not grow")
                continue
            answers = server.answers([f"execute if block 2 {y} 0 {kind}_mushroom_block" for y in range(FLOOR + 1, FLOOR + 15)], asking=True)
            found.append(sum("Test passed" in " ".join(answer) for answer in answers))
        return found
    for pack in ("", "hidden", "empty"):
        if pack:
            server.setup(f'datapack enable "file/{pack}"')
        context.case(f"the tag with {pack or 'no'} pack", lambda: server.ask(f"execute if block 0 {FLOOR - 1} 0 #minecraft:{TAG}"))
        for block in BLOCKS:
            context.case(f"{block}, {pack or 'no'} pack", lambda: {kind: cap(kind, block) for kind in ("red", "brown")})
        if pack:
            server.setup(f'datapack disable "file/{pack}"')
