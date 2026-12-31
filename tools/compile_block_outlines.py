#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Writes src/gameplay/block_outlines_data.cpp from official recordings of the probe blocks/outlines.

    compile_block_outlines.py <recordings>/official/<version>/blocks/outlines.jsonl <blocks report of that version>
                              [<recordings>/official/<older version>/blocks/outlines.jsonl]

A recording holds the shadows of every state on a 16 by 16 grid from the south, the east and above. This finds boxes
that throw the same shadows: the collision boxes up to the top of the cell, one box, the boxes of the sides a state has
joined together, or the largest body with these shadows. Blocks whose every state is of the first kind are left out.
Blocks that stand off their middle by their place are fitted in all recorded yards. Differences
of an older version are reported.
"""
import itertools
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SETTINGS = json.loads((ROOT / "tools/probe/topics/blocks/outlines.json").read_text(encoding="utf-8"))["defaults"]
TARGET = (8, -40, 8)
YARDS = [tuple(a + int(b) for a, b in zip(TARGET, yard.split())) for yard in SETTINGS["yards"]]
# The most a block stands off its middle to the sides and down (src/gameplay/shifted_shapes.cpp).
SHIFTS = ((0, 0), (.25, 0), (.25, .2), (.125, 0))
EMPTY = ("0" * 64,) * 3


def signed(value, bits):
    value &= (1 << bits) - 1
    return value - (1 << bits) if value >> bits - 1 else value


def off_middle(place, sides, down):
    x, _, z = place
    k = signed(x * 3129871, 32) ^ (z * 116129781)
    m = signed(k * k * 42317861 + k * 11, 64) >> 16

    def aside(v):
        return max(-sides, min(sides, ((v & 15) / 15 - .5) * .5)) if sides else 0
    return aside(m), ((m >> 4 & 15) / 15 - 1) * down, aside(m >> 8)


def shadows(boxes, by=(0, 0, 0)):
    """The shadows of boxes in sixteenths, moved by `by`: from the south, the east and above."""
    moved = [[box[i] / 16 + by[i % 3] for i in range(6)] for box in boxes]
    grid = [(i + .5) / 16 for i in range(16)]

    def view(across, up):
        rows = []
        for v in grid:
            row = 0
            for box in moved:
                if box[up] < v < box[up + 3]:
                    row |= sum(0x8000 >> i for i, u in enumerate(grid) if box[across] < u < box[across + 3])
            rows.append(f"{row:04x}")
        return "".join(rows)
    return view(0, 1), view(2, 1), view(0, 2)


def cells(shadow):
    return [[int(shadow[4 * v:4 * v + 4], 16) >> 15 - u & 1 for u in range(16)] for v in range(16)]


def extent(lines):
    found = [i for i, line in enumerate(lines) if any(line)]
    return (found[0], found[-1] + 1) if found else (0, 0)


def one_box(look):
    south, east, top = map(cells, look)
    y0, y1 = extent(south)
    x0, x1 = extent(list(zip(*south)))
    z0, z1 = extent(list(zip(*east)))
    return [(x0, y0, z0, x1, y1, z1)]


def body(look):
    """The largest body with these shadows, cut into boxes."""
    south, east, top = map(cells, look)
    left = {(x, y, z) for x, y, z in itertools.product(range(16), repeat=3) if south[y][x] and east[y][z] and top[z][x]}
    out = []
    while left:
        x0, y0, z0 = min(left)
        x1, y1, z1 = x0 + 1, y0 + 1, z0 + 1

        def whole(*box):
            return all(c in left for c in itertools.product(*(range(box[i], box[i + 3]) for i in range(3))))
        while whole(x0, y0, z0, x1, y1 + 1, z1):
            y1 += 1
        while whole(x0, y0, z0, x1 + 1, y1, z1):
            x1 += 1
        while whole(x0, y0, z0, x1, y1, z1 + 1):
            z1 += 1
        left -= set(itertools.product(range(x0, x1), range(y0, y1), range(z0, z1)))
        out.append((x0, y0, z0, x1, y1, z1))
    return out


def properties(text):
    return dict(pair.split("=") for pair in text.split(",") if pair)


def joined(values):
    return ",".join(f"{key}={value}" for key, value in sorted(values.items()))


def recording(path):
    """{block: (default looks by yard, {properties: look})}, the blocks recorded as another one filled in."""
    out, borrowed = {}, {}
    for line in open(path, encoding="utf-8"):
        row = json.loads(line)
        if row["record"] == "case" and row.get("value"):
            value = row["value"]
            looks = [look and tuple(look) for look in value["default"]]
            out[row["case"]] = looks, {key: look and tuple(look) for key, look in value.get("states", {}).items()}
            if "as" in value:
                borrowed[row["case"]] = value["as"]
    for block, leader in borrowed.items():
        out[block] = out[block][0], out[leader][1]
    return out


def collision():
    """{block or state: boxes in sixteenths up to the top of the cell}."""
    out = {}
    for line in (ROOT / "tests/fixtures/collision/collision-1.21.8.tsv").read_text(encoding="utf-8").splitlines():
        if line.startswith("#"):
            continue
        name, boxes = line.split("\t")
        found = [] if boxes == "-" else [tuple(int(n) / 2 for n in box.split(",")) for box in boxes.split(";")]
        out[name.removeprefix("minecraft:")] = [(*box[:4], min(box[4], 16), box[5]) for box in found if box[1] < 16]
    return out


def main():
    recorded, report = recording(sys.argv[1]), json.load(open(sys.argv[2], encoding="utf-8"))
    older = recording(sys.argv[3]) if len(sys.argv) > 3 else {}
    solid = collision()
    shapes, table, doubtful = {}, [], []
    for name, block in report.items():
        name = name.removeprefix("minecraft:")
        if name not in recorded:
            continue
        looks, states = recorded[name]
        ignored = {"waterlogged", *SETTINGS["same"].get(name, ())}

        def key_of(values):
            return joined({key: value for key, value in values.items() if key not in ignored})
        known = {key_of(properties(text)): look for text, look in states.items()}
        listed = [state.get("properties", {}) for state in block["states"]]
        default = next(state.get("properties", {}) for state in block["states"] if state.get("default"))
        known.setdefault(key_of(default), looks[0])
        # A player whom a portal takes away hears nothing more, so where two recordings differ, the one with fewer
        # shadows is the whole one.
        first, others = older.get(name, ([None], {}))
        for text, look in {joined(default): first[0], **others}.items():
            key = key_of(properties(text))
            if look and known.get(key) not in (None, look):
                print(f"{name}[{text}] differs in the older version", file=sys.stderr)
                known[key] = min(known[key], look, key=lambda look: sum(int(digit, 16).bit_count() for digit in "".join(look)))
        if looks[0] != known[key_of(default)]:
            looks = [known[key_of(default)]]
        fitted, alone = {}, {}

        def fit(values, boxes, shift):
            """Whether the boxes throw the state's shadows, the default state's in every yard."""
            if shadows(boxes, off_middle(YARDS[0], *shift)) != known[key_of(values)]:
                return False
            return key_of(values) != key_of(default) or all(
                shadows(boxes, off_middle(yard, *shift)) == look for yard, look in zip(YARDS, looks) if look)

        # The state of each side alone, for the blocks made of sides.
        plain = {key: "none" if "none" in seen else "false" for key, seen in
                 ((key, {values[key] for values in listed}) for key in default) if seen & {"none", "false"}}

        def sides(values):
            out, empty = [], {**values, **plain}
            for key, value in values.items():
                if key in plain and value != plain[key]:
                    out += fitted.get(key_of({**empty, key: value}), (0, []))[1]
            return list(dict.fromkeys(out + ([] if fitted.get(key_of(empty), (0, [])) [1] == [(0, 0, 0, 16, 16, 16)] else fitted.get(key_of(empty), (0, []))[1])))

        for values in sorted(listed, key=lambda values: sum(values.get(key) != value for key, value in plain.items())):
            key = key_of(values)
            if key in fitted or known.get(key) is None:
                continue
            look = known[key]
            own = solid.get(name, solid.get(f"{name}[{joined(values)}]", []))
            tries = [("collision", own)]
            if look != EMPTY:
                (x0, y0, z0, x1, y1, z1), = one_box(look)
                # One that stands off its middle is even about the middle itself.
                wide, deep, high = x1 - x0, z1 - z0, y1 - y0
                for across, along, up in itertools.product((wide, wide - 1, wide + 1), (deep, deep - 1, deep + 1), (0, 1, 2, 3, 4)):
                    if y0 == 0:
                        tries.append(("shifted", [(8 - across / 2, 0, 8 - along / 2, 8 + across / 2, min(high + up, 16), 8 + along / 2)]))
                tries.append(("box", [(x0, y0, z0, x1, y1, z1)]))
                tries.append(("sides", sides(values)))
                tries.append(("body", body(look)))
            else:
                tries.append(("none", []))
            kinds = [("collision", (0, 0)), ("collision", (.25, 0)), ("collision", (.125, 0)), ("box", (0, 0)), ("none", (0, 0)), ("sides", (0, 0)),
                     *(("shifted", shift) for shift in SHIFTS[1:]), ("body", (0, 0))]
            for wanted, shift in kinds:
                found = next(((wanted, boxes, shift) for kind, boxes in tries if kind == wanted and (boxes or kind != "sides") and fit(values, boxes, shift)), None)
                if found:
                    fitted[key] = found
                    break
            else:
                sys.exit(f"{name}[{key}]: no boxes for {look}")
            if fitted[key][0] == "body":
                doubtful.append(f"{name}[{key}]")
        missing = [values for values in listed if key_of(values) not in fitted]
        if missing:
            print(f"{name}: {len(missing)} states not recorded", file=sys.stderr)
        if all(kind == "collision" for kind, _, _ in fitted.values()):
            continue
        run = []
        for values in listed:
            kind, boxes, shift = fitted.get(key_of(values), ("collision", [], (0, 0)))
            number = 0 if kind == "collision" else shapes.setdefault((tuple(boxes), shift), len(shapes) + 1)
            if run and run[-1][1] == number:
                run[-1][0] += 1
            else:
                run.append([1, number])
        table.append((name, run))
    print(f"{len(table)} blocks, {len(shapes)} outlines, {len(doubtful)} from the shadows alone: {doubtful[:40]}", file=sys.stderr)
    write(shapes, table)


def write(shapes, table):
    print("// SPDX-License-Identifier: AGPL-3.0-only")
    print("// Generated by tools/compile_block_outlines.py from official recordings (blocks/outlines); do not edit.")
    print('#include "block_outlines.hpp"\n')
    print("namespace circuit::gameplay::physics::outlines {\n// In half sixteenths of a block.\nconst Box boxes[] = {")
    first, firsts = 0, []
    for (boxes, shift) in shapes:
        firsts.append((first, len(boxes), shift))
        first += len(boxes)
        for box in boxes:
            print("    {" + ", ".join(str(round(2 * n)) for n in box) + "},")
    print("};\nconst Shape shapes[] = {\n    {0, 0, 0, 0},")
    for first, count, (sides, down) in firsts:
        print(f"    {{{first}, {count}, {sides}F, {down}F}},".replace("0F", "0"))
    print("};\n// States in order: how many, and which shape; 0 is the collision's.\nconst Run runs[] = {")
    first, blocks = 0, []
    for name, run in table:
        blocks.append((name, first, len(run)))
        first += len(run)
        for at in range(0, len(run), 12):
            print("    " + " ".join(f"{{{count}, {shape}}}," for count, shape in run[at:at + 12]))
    print("};\nconst Block blocks[] = {")
    for name, first, count in sorted(blocks):
        print(f'    {{"{name}", {first}, {count}}},')
    print("};\nconst std::size_t block_count = sizeof blocks / sizeof *blocks;\n} // namespace circuit::gameplay::physics::outlines")


main()
