# SPDX-License-Identifier: AGPL-3.0-only
"""Normal world 1729. Eight chest seeds 1..8 per wreck and ruin table,
four searches per custom destination and 16 master sellers. A blank map
without a new id means no target. Match decorations to referenced starts,
compare repeated searches with skipping on and off and compare the actual
pixels before and after restart. Advancing an id on failure would change
allocation independently of the delivered item.
"""
import sys
import zlib
from pathlib import Path

from probekit import nbt
from probekit.containers import contents, open_block
from probekit.scene import body, restart

# Use the repository's existing region reader for the flushed official world.
sys.path.insert(0, str(Path(__file__).resolve().parents[3]))
try:
    from worldgen.region import World
finally:
    sys.path.pop(0)

TARGETS = {"absent": ("maptest:none", "red_x", 1, True),
           "near": ("minecraft:on_treasure_maps", "red_x", 1, True),
           "far": ("minecraft:on_treasure_maps", "red_x", 60, True),
           "repeat": ("minecraft:on_treasure_maps", "red_x", 60, False),
           "mansion": ("minecraft:on_woodland_explorer_maps", "mansion", 60, False)}


def prepare(context):
    files = {"structure_tag:maptest/none.json": {"values": []}}
    for name, (tag, decoration, radius, skip) in TARGETS.items():
        function = {"function": "minecraft:exploration_map", "destination": tag, "decoration": "minecraft:" + decoration,
                    "zoom": 1, "search_radius": radius, "skip_existing_chunks": skip}
        entry = {"type": "minecraft:item", "name": "minecraft:map", "functions": [function]}
        files[f"loot_table:maptest/{name}.json"] = {"type": "minecraft:chest", "pools": [{"rolls": 1, "entries": [entry]}]}
    context.server.pack("maptest", files)


def saved(s):
    s.setup("save-all flush")
    files = {}
    if s.kind != "official":
        return {"maps": None, "starts": None}
    for path in sorted((s.world / "data").glob("map_*.dat")):
        tag = nbt.read(path)["data"]
        pixels = bytes(i & 255 for i in tag.pop("colors"))
        files[path.stem] = [tag, zlib.compress(pixels).hex()]
    counts = []
    for (x, z), chunk in World(s.world).columns():
        structures = chunk.get("structures", {})
        for kind, start in structures.get("starts", {}).items():
            if start.get("id") != "INVALID" and kind.split(":")[-1] in ("buried_treasure", "mansion", "monument", "trial_chambers"):
                counts.append([x, z, kind, start.get("references")])
    return {"maps": files, "starts": sorted(counts)}


def run(context):
    s = context.server
    s.setup("tick rate 100", "fill -3 239 -3 3 239 5 stone", "?fill -3 240 -3 3 245 5 air")
    # A first search can take longer than a connection lasts. Search before anyone joins.
    for tag in ("on_treasure_maps", "on_ocean_explorer_maps", "on_woodland_explorer_maps"):
        s.ask(f"execute positioned 0 240 2 run locate structure #minecraft:{tag}")
    c = s.join("alice")
    s.setup("tp alice 0.5 240 0.5 0 30")
    s.step(6)
    context.case("initial files", lambda: saved(s))

    def offers():
        sellers = []
        for _ in range(16):
            s.setup('summon villager 1.5 240 2.5 {Tags:[maps],NoAI:1b,Xp:300,VillagerData:'
                    '{profession:"minecraft:cartographer",level:5,type:"minecraft:plains"}}')
            sellers.append(body(s, "@e[tag=maps,limit=1]", "Offers.Recipes", optional=True))
            s.setup("kill @e[tag=maps]")
            s.step()
        return sellers
    context.case("master cartographers", offers)
    context.case("after trades", lambda: saved(s))

    def chest(table, seed):
        s.setup("?setblock 0 240 2 air", "?kill @e[type=item]",
                f'setblock 0 240 2 chest{{LootTable:"{table}",LootTableSeed:{seed}L}}')
        seen = open_block(context, c, 0, 240, 2)
        return [contents(s, 0, 240), seen]

    if not context.data.get("feature_packs"):
        for table in ("shipwreck_map", "underwater_ruin_big", "underwater_ruin_small"):
            context.case(table, lambda: [chest(f"minecraft:chests/{table}", seed) for seed in range(1, 9)])
        context.case("after wrecks", lambda: saved(s))
        for target in TARGETS:
            context.case(target, lambda: [chest(f"maptest:{target}", seed) for seed in range(1, 5)])
        context.case("after searches", lambda: saved(s))

    context.case("before restart", lambda: saved(s))
    restart(s)
    s.load(0, 0, 15, 15)
    context.case("reopened", lambda: [contents(s, 0, 240), saved(s)])
    if not context.data.get("feature_packs"):
        c = s.join("alice")
        context.case("new allocation", lambda: [chest("maptest:repeat", 1), saved(s)])
