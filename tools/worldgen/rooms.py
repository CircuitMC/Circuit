#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Learn what each kind of structure piece writes, from recorded official worlds.

Every saved structure start names its pieces with their box and bearing. This
tool turns the recorded blocks of all pieces of one kind into the coordinates
of the piece and keeps the block that most of them agree on: neighbours that
were built later cover different cells in each. A cell that still shows the
ground of the world was not written. Example, for a flat world of netherrack:

    rooms.py --dimension the_nether --structure minecraft:fortress \\
        --ground netherrack --form text recordings/dense

`--form code` writes the tables that src/server/*_plans.cpp holds. Supports are
learned from a second world with air under the pieces (`--hollow`).
"""
import argparse
import array
import collections
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import region  # noqa: E402

# The world direction of +x and of +z inside a piece, by its saved bearing.
AXES = {0: ("east", "south"), 1: ("south", "west"), 2: ("east", "north"), 3: ("south", "east")}
OPPOSITE = {"east": "west", "west": "east", "south": "north", "north": "south"}


def turned(state, bearing):
    """The state with its directions named by the axes of the piece."""
    name, _, rest = state.partition("[")
    if not rest or name.endswith(("_fence", "_bars")):
        # What a fence joins follows from its neighbours, not from the piece.
        return name
    x, z = AXES[bearing]
    names = {x: "+x", OPPOSITE[x]: "-x", z: "+z", OPPOSITE[z]: "-z"}
    fields = {}
    for field in rest[:-1].split(","):
        key, value = field.split("=")
        if key == "axis" and value != "y":
            value = "x" if (value == "x") == (bearing in (0, 2)) else "z"
        elif key in ("shape", "hinge") and bearing in (2, 3):
            # These two frames are mirrored.
            value = value.replace("left", "?").replace("right", "left").replace("?", "right")
        fields[names.get(key, key)] = names.get(value, value)
    return name + "[" + ",".join(f"{k}={fields[k]}" for k in sorted(fields)) + "]"


class Recording:
    def __init__(self, root, dimension, structure):
        self.states, self.ids, self.columns, self.pieces = [], {}, {}, []
        for place, column in region.World(Path(root) / dimension).columns():
            for name, start in column.get("structures", {}).get("starts", {}).items():
                if name == structure and start.get("id") != "INVALID":
                    self.pieces += start.get("Children", [])
            if column["Status"] != "minecraft:full":
                continue
            sections = {}
            for section in column["sections"]:
                if "block_states" not in section:
                    continue
                palette, cells = region.section_states(section)
                palette = [self.number(name) for name in palette]
                sections[section["Y"]] = palette[0] if cells is None else array.array("H", (palette[c] for c in cells))
            self.columns[tuple(place)] = sections

    def number(self, state):
        if state not in self.ids:
            self.ids[state] = len(self.states)
            self.states.append(state)
        return self.ids[state]

    def at(self, x, y, z):
        column = self.columns.get((x >> 4, z >> 4))
        if column is None:
            return None
        section = column.get(y >> 4)
        if section is None or isinstance(section, int):
            return section
        return section[(y & 15) * 256 + (z & 15) * 16 + (x & 15)]


def collect(recordings, tag, below):
    kinds = collections.defaultdict(lambda: [0, [0, 0, 0], collections.defaultdict(collections.Counter)])
    for world in recordings:
        memo = {}
        for piece in world.pieces:
            x0, y0, z0, x1, y1, z1 = piece["BB"]
            bearing = piece["O"]
            if bearing not in AXES:
                continue
            kind = piece["id"].removeprefix("minecraft:")
            for field in tag:
                if field in piece:
                    kind += f"/{field}={piece[field]}"
            side = bearing in (1, 3)
            size = [(z1 - z0 if side else x1 - x0) + 1, y1 - y0 + 1, (x1 - x0 if side else z1 - z0) + 1]
            entry = kinds[kind]
            entry[0] += 1
            entry[1] = [max(a, b) for a, b in zip(entry[1], size)]
            for x in range(size[0]):
                for z in range(size[2]):
                    wx = x1 - z if bearing == 1 else x0 + z if bearing == 3 else x0 + x
                    wz = z0 + z if bearing == 0 else z1 - z if bearing == 2 else z0 + x
                    for y in range(-below, size[1]):
                        state = world.at(wx, y0 + y, wz)
                        if state is None:
                            continue
                        key = state, bearing
                        if key not in memo:
                            memo[key] = turned(world.states[state], bearing)
                        entry[2][y, z, x][memo[key]] += 1
    return kinds


def agreed(cells, share, ground, merge):
    """(state by cell, cells without a majority); None is the ground of the world."""
    grid, loose = {}, {}
    for place, counts in cells.items():
        grouped = collections.Counter()
        for state, n in counts.items():
            grouped[merge.get(state, state)] += n
        state, n = grouped.most_common(1)[0]
        if n < share * sum(grouped.values()):
            loose[place] = grouped
        grid[place] = None if state.partition("[")[0] in ground else state
    return grid, loose


def boxes(grid):
    """An exact cover by few boxes: the largest box of one state first."""
    left = {p: s for p, s in grid.items() if s is not None}
    out = []
    while left:
        best = None
        for (y, z, x), state in left.items():
            for order in ("xzy", "zxy", "yxz", "xyz"):
                end = {"x": x, "y": y, "z": z}
                low = {"x": x, "y": y, "z": z}
                for axis in order:
                    while True:
                        trial = dict(end)
                        trial[axis] += 1
                        edge = {a: range(low[a], trial[a] + 1) for a in "xyz"}
                        edge[axis] = (trial[axis],)
                        if all(left.get((b, c, a)) == state for a in edge["x"] for b in edge["y"] for c in edge["z"]):
                            end = trial
                        else:
                            break
                volume = (end["x"] - x + 1) * (end["y"] - y + 1) * (end["z"] - z + 1)
                if best is None or volume > best[0]:
                    best = volume, state, (x, y, z), (end["x"], end["y"], end["z"])
        _, state, low, high = best
        out.append((low, high, state))
        for a in range(low[0], high[0] + 1):
            for b in range(low[1], high[1] + 1):
                for c in range(low[2], high[2] + 1):
                    del left[b, c, a]
    return out


def footings(grid, size):
    """Rectangles of the columns that reach down below the piece."""
    flat = {(0, z, x): "foot" for z in range(size[2]) for x in range(size[0])
            if grid.get((-1, z, x)) not in (None, "air", "cave_air")}
    return [(low[0], low[2], high[0], high[2]) for low, high, _ in boxes(flat)]


def code(name, rooms):
    """Tables for recorded_rooms.hpp."""
    states = {}
    lines = []
    for kind, covered, feet in rooms:
        label = kind.replace("/", "_").replace("=", "")
        lines.append(f"constexpr RoomBox {label}_boxes[]{{")
        row = ""
        for low, high, state in covered:
            item = "{" + ",".join(map(str, (*low, *high, states.setdefault(state, len(states))))) + "},"
            if len(row) + len(item) > 112:
                lines.append("    " + row)
                row = ""
            row += item
        lines += ["    " + row, "};"]
        if feet:
            lines += [f"constexpr Footing {label}_feet[]{{",
                      "    " + "".join("{" + ",".join(map(str, f)) + "}," for f in feet), "};"]
    print(f"constexpr std::string_view {name}_states[]{{")
    for state in states:
        print(f'    "{state}",')
    print("};")
    print("\n".join(lines))
    print(f"constexpr NamedRoom {name}_table[]{{")
    for kind, _, feet in rooms:
        label = kind.replace("/", "_").replace("=", "")
        print(f'    {{"{kind}", {{{label}_boxes, {label + "_feet" if feet else "{}"}}}}},')
    print("};")


def show(grid, size, below):
    letters = {}
    alphabet = iter("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789" + "*" * 999)
    for first in range(-below, size[1], 12):
        layers = range(first, min(first + 12, size[1]))
        print("    " + " ".join(f"y{y}".ljust(size[0]) for y in layers))
        for z in range(size[2]):
            row = []
            for y in layers:
                text = ""
                for x in range(size[0]):
                    state = grid.get((y, z, x), "")
                    if state is None or state == "":
                        text += " " if state is None else "-"
                    elif state == "air":
                        text += "."
                    else:
                        if state not in letters:
                            letters[state] = next(alphabet)
                        text += letters[state]
                row.append(text.ljust(2))
            print("    " + " ".join(row))
    for state, letter in letters.items():
        print(f"  {letter} {state}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("recording", nargs="+", type=Path)
    parser.add_argument("--dimension", required=True)
    parser.add_argument("--structure", required=True)
    parser.add_argument("--ground", action="append", default=[], help="a block that means: not written")
    parser.add_argument("--tag", action="append", default=[], help="a saved field that makes kinds of its own")
    parser.add_argument("--merge", action="append", default=[], help="state=name: states that are drawn at random")
    parser.add_argument("--share", type=float, default=0.6, help="the part of the pieces that must agree")
    parser.add_argument("--below", type=int, default=0, help="layers under the box to show")
    parser.add_argument("--hollow", action="append", type=Path, default=[], help="a recording to learn the supports from")
    parser.add_argument("--skip", action="append", default=[], help="a block that the builder places itself")
    parser.add_argument("--name", default="room", help="the name of the tables of `--form code`")
    parser.add_argument("--kind", action="append", default=[])
    parser.add_argument("--form", choices=("text", "boxes", "code"), default="text")
    args = parser.parse_args()
    merge = dict(text.rsplit(":", 1) for text in args.merge)
    worlds = [Recording(root, args.dimension, args.structure) for root in args.recording]
    supports = {}
    if args.hollow:
        hollow = [Recording(root, args.dimension, args.structure) for root in args.hollow]
        for kind, (_, size, cells) in collect(hollow, args.tag, 1).items():
            supports[kind] = footings(agreed(cells, args.share, set(args.ground), merge)[0], size)
    rooms = []
    for kind, (count, size, cells) in sorted(collect(worlds, args.tag, args.below).items()):
        if args.kind and kind.partition("/")[0] not in args.kind:
            continue
        grid, loose = agreed(cells, args.share, set(args.ground), merge)
        if args.form == "code":
            for place, state in grid.items():
                if state is not None and state.partition("[")[0] in args.skip:
                    grid[place] = None
            rooms.append((kind, boxes({p: s for p, s in grid.items() if p[0] >= -args.below}), supports.get(kind, [])))
            print(f"{kind}: {count} pieces, {len(loose)} cells without agreement", file=sys.stderr)
            continue
        print(f"# {kind}: {count} pieces, {size[0]} x {size[1]} x {size[2]}, {len(loose)} cells without agreement")
        if args.form == "text":
            show(grid, size, args.below)
            for place, counts in sorted(loose.items())[:12]:
                print(f"  ? y {place[0]} z {place[1]} x {place[2]}: {counts.most_common(4)}")
        else:
            for low, high, state in boxes(grid):
                print("{" + ",".join(map(str, (*low, *high))) + "} " + state)
    if args.form == "code":
        code(args.name, rooms)


if __name__ == "__main__":
    main()
