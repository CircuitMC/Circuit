#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Data packs that single out one rule of world generation for `record.py --pack`.

sparse: biomes keep only the named placed features, and each feature is tried in
one of --chance columns. Most features then have no neighbour that could change
their result, so a difference is a fault of the rule and not of the load order.
`--chance 1` keeps the features as dense as they are; an unknown name keeps none.

dense: a flat dimension without features in which one structure stands close to
the next, for `rooms.py`.

    packs.py sparse out/lava 81 generated/data/minecraft/worldgen --chance 9 spring_lava
    packs.py dense out/fort 81 the_nether nether_wastes nether_complexes fortress 20 8 bedrock:1 netherrack:110
"""
import argparse
import json
from pathlib import Path


def write(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value))


def sparse(args):
    to = args.out / "data/minecraft/worldgen"
    for path in (args.worldgen / "biome").glob("*.json"):
        biome = json.loads(path.read_text())
        biome["features"] = [[f for f in step if f.partition(":")[2] in args.feature] for step in biome["features"]]
        write(to / "biome" / path.name, biome)
    for name in args.feature:
        path = args.worldgen / "placed_feature" / f"{name}.json"
        if args.chance > 1 and path.exists():
            placed = json.loads(path.read_text())
            placed["placement"].insert(0, {"type": "minecraft:rarity_filter", "chance": args.chance})
            write(to / "placed_feature" / path.name, placed)


def dense(args):
    to = args.out / "data/minecraft"
    layers = [layer.rsplit(":", 1) for layer in args.layer]
    write(to / f"dimension/{args.dimension}.json", {
        "type": f"minecraft:{args.dimension}",
        "generator": {"type": "minecraft:flat", "settings": {
            "biome": f"minecraft:{args.biome}", "lakes": False, "features": False,
            "layers": [{"block": f"minecraft:{block}", "height": int(height)} for block, height in layers],
            "structure_overrides": [f"minecraft:{args.set}"]}}})
    write(to / f"worldgen/structure_set/{args.set}.json", {
        "structures": [{"structure": f"minecraft:{args.structure}", "weight": 1}],
        "placement": {"type": "minecraft:random_spread", "salt": 4711, "spacing": args.spacing, "separation": args.separation}})


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    kinds = parser.add_subparsers(required=True)
    one = kinds.add_parser("sparse")
    one.add_argument("out", type=Path)
    one.add_argument("format", type=int)
    one.add_argument("worldgen", type=Path, help="the worldgen folder of the data generator of the same release")
    one.add_argument("feature", nargs="+")
    one.add_argument("--chance", type=int, default=1)
    one.set_defaults(run=sparse)
    two = kinds.add_parser("dense")
    two.add_argument("out", type=Path)
    two.add_argument("format", type=int)
    for name in ("dimension", "biome", "set", "structure"):
        two.add_argument(name)
    two.add_argument("spacing", type=int)
    two.add_argument("separation", type=int)
    two.add_argument("layer", nargs="+", help="block:height, from the bottom")
    two.set_defaults(run=dense)
    args = parser.parse_args()
    write(args.out / "pack.mcmeta", {"pack": {"description": "one rule of world generation", "pack_format": args.format}})
    args.run(args)


if __name__ == "__main__":
    main()
