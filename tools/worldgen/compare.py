#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Compare generated columns with an official recording, block by block.

    compare.py --official recordings/a/overworld --terrain area.dump [--repeat recordings/b/overworld]

--repeat is a second official recording of the same seed. Cells on which the
two official runs disagree depend on the order in which the official server
decorated neighbouring columns; they are counted separately. So are leaves that
differ in their distance alone: a frozen official world still holds the distance
from before the leaf's first tick, and the generated one the settled distance.
"""
import argparse
import array
import collections
import json
import sys

import region


class Dump:
    """The output of terrain-dump."""

    def __init__(self, path):
        self.stream = open(path, "rb")
        if self.line() != "circuit-terrain 1":
            raise ValueError(f"{path} is not a terrain dump")
        self.bottom, self.height = (int(v) for v in self.line().split())
        self.states = [self.line() for _ in range(int(self.line()))]
        self.biomes = [self.line().removeprefix("minecraft:") for _ in range(int(self.line()))]
        if self.line() != "data":
            raise ValueError("damaged terrain dump")

    def line(self):
        return self.stream.readline().decode().rstrip("\n")

    def columns(self):
        blocks, quarters = self.height * 256, self.height // 4 * 16
        while head := self.stream.read(8):
            x, z = array.array("i", head)
            body = array.array("H", self.stream.read(2 * (blocks + quarters)))
            yield (x, z), body[:blocks], body[blocks:]


def official(root, bottom, height):
    """All cells of one saved column as lists of names, bottom first."""
    blocks, biomes = ["air"] * (height * 256), [""] * (height // 4 * 16)
    for section in root["sections"]:
        at = section["Y"] * 16 - bottom
        if at < 0 or at >= height or "block_states" not in section:
            continue
        palette, cells = region.section_states(section)
        blocks[at * 256:(at + 16) * 256] = [palette[0]] * 4096 if cells is None else [palette[i] for i in cells]
        palette, cells = region.section_biomes(section)
        biomes[at * 4:(at + 16) * 4] = [palette[0]] * 64 if cells is None else [palette[i] for i in cells]
    return blocks, biomes


def clusters(cells):
    """Groups of differing cells that touch, corners included."""
    left = dict(cells)
    while left:
        seed = next(iter(left))
        group, work = {seed: left.pop(seed)}, [seed]
        while work:
            x, y, z = work.pop()
            for dx in (-1, 0, 1):
                for dy in (-1, 0, 1):
                    for dz in (-1, 0, 1):
                        near = (x + dx, y + dy, z + dz)
                        if near in left:
                            group[near] = left.pop(near)
                            work.append(near)
        yield group


def plain(state):
    return state.partition("[")[0]


def leaf(state):
    """The state without the distance of a leaf."""
    name, _, rest = state.partition("[")
    if not name.endswith("_leaves"):
        return state
    return name + "[" + ",".join(p for p in rest.split(",") if not p.startswith("distance="))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--official", required=True)
    parser.add_argument("--terrain", required=True)
    parser.add_argument("--repeat")
    parser.add_argument("--limit", type=int, default=40, help="rows of each table")
    parser.add_argument("--json", help="write every difference here")
    args = parser.parse_args()
    saved = dict(region.World(args.official).columns())
    again = dict(region.World(args.repeat).columns()) if args.repeat else {}
    dump = Dump(args.terrain)
    differing, unstable, compared, missing, exact, distances = {}, 0, 0, 0, 0, 0
    biome_cells = 0
    for (x, z), cells, quarters in dump.columns():
        root = saved.get((x, z))
        if root is None or root["Status"] != "minecraft:full":
            missing += 1
            continue
        compared += 1
        want, places = official(root, dump.bottom, dump.height)
        other = official(again[(x, z)], dump.bottom, dump.height)[0] if (x, z) in again else None
        have = [dump.states[i] for i in cells]
        biome_cells += sum(a != dump.biomes[b] for a, b in zip(places, quarters))
        if other is not None:
            unstable += sum(a != b and leaf(a) != leaf(b) for a, b in zip(want, other))
        if want == have:
            exact += 1
            continue
        before = len(differing)
        for i, (a, b) in enumerate(zip(want, have)):
            if a == b or (other is not None and leaf(other[i]) != leaf(a)):
                continue
            if leaf(a) == leaf(b):
                distances += 1
            else:
                differing[(x * 16 + i % 16, dump.bottom + i // 256, z * 16 + i // 16 % 16)] = (a, b)
        exact += len(differing) == before
    print(f"columns: {compared} compared, {exact} equal, {missing} without a finished official column")
    print(f"cells: {len(differing)} differ of {compared * dump.height * 256}; "
          f"{unstable} differ between the two official runs; {distances} leaves differ in distance alone; "
          f"biome cells: {biome_cells} differ")
    pairs = collections.Counter((plain(a), plain(b)) if plain(a) != plain(b) else (a, b) for a, b in differing.values())
    print("\nofficial -> generated")
    for (a, b), count in pairs.most_common(args.limit):
        print(f"{count:8d}  {a} -> {b}")
    kinds = collections.defaultdict(list)
    for group in clusters(differing):
        names = collections.Counter()
        for a, b in group.values():
            names.update({plain(a), plain(b)})
        key = " ".join(sorted(n for n, c in names.most_common(3)))
        kinds[key].append(group)
    print("\ngroups of touching cells, by their most common blocks")
    for key, groups in sorted(kinds.items(), key=lambda e: -sum(map(len, e[1])))[:args.limit]:
        largest = max(groups, key=len)
        x, y, z = min(largest)
        print(f"{sum(map(len, groups)):8d} cells in {len(groups):5d} groups  {key}  largest {len(largest)} at {x} {y} {z}")
    if args.json:
        with open(args.json, "w") as out:
            json.dump([[*at, *states] for at, states in sorted(differing.items())], out)
    return 0 if not differing and not biome_cells else 1


if __name__ == "__main__":
    sys.exit(main())
