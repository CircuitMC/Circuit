#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Compare two Java Edition world directories field by field.

    compare_worlds.py before after [--skip PATTERN]... [--limit 3] [--full]

Every tag keeps its type. Chunks are matched by position, entities by UUID, block entities by position and sections by
height, so the order of a list does not matter where the game gives it none. Differences are grouped by the field and
what happened to it, with a count and a few places.
"""
import argparse
import collections
import fnmatch
import gzip
import json
import re
import struct
import sys
import zlib
from pathlib import Path

NUMBERS = {1: ("b", "b"), 2: ("h", "s"), 3: ("i", ""), 4: ("q", "L"), 5: ("f", "f"), 6: ("d", "d")}
ARRAYS = {7: ("b", "B"), 11: ("i", "I"), 12: ("q", "L")}
FOLDERS = {"overworld": "", "the_nether": "DIM-1", "the_end": "DIM1"}


class Leaf(str):
    """A number or string with its type, as SNBT."""


class Reader:
    def __init__(self, data):
        self.data, self.at = data, 0

    def take(self, form):
        values = struct.unpack_from(">" + form, self.data, self.at)
        self.at += struct.calcsize(">" + form)
        return values

    def text(self):
        size, = self.take("H")
        raw = self.data[self.at:self.at + size]
        self.at += size
        return raw.decode("utf-8", "surrogateescape")

    def value(self, kind):
        if kind in NUMBERS:
            form, suffix = NUMBERS[kind]
            return Leaf(f"{self.take(form)[0]!r}{suffix}")
        if kind in ARRAYS:
            form, name = ARRAYS[kind]
            count, = self.take("i")
            return Leaf(f"[{name};" + ",".join(map(str, self.take(f"{count}{form}"))) + "]")
        if kind == 8:
            return Leaf(json.dumps(self.text(), ensure_ascii=False))
        if kind == 9:
            element, count = self.take("bi")
            return [self.value(element) for _ in range(count)]
        if kind == 10:
            out = {}
            while (inner := self.take("b")[0]):
                name = self.text()
                out[name] = self.value(inner)
            return out
        raise ValueError(f"unknown tag {kind}")


def parse(data):
    reader = Reader(data)
    kind, = reader.take("b")
    reader.text()
    return reader.value(kind)


def read_file(path):
    raw = path.read_bytes()
    return parse(gzip.decompress(raw) if raw[:2] == b"\x1f\x8b" else raw)


def region(path):
    raw = path.read_bytes()
    for i in range(min(1024, len(raw) // 4)):
        entry, = struct.unpack_from(">I", raw, i * 4)
        if not entry:
            continue
        at = (entry >> 8) * 4096
        size, form = struct.unpack_from(">IB", raw, at)
        body = raw[at + 5:at + 4 + size]
        if form & 128:
            x, z = map(int, path.stem.split(".")[1:3])
            body = (path.parent / f"c.{x * 32 + i % 32}.{z * 32 + i // 32}.mcc").read_bytes()
        form &= 127
        yield parse(zlib.decompress(body) if form == 2 else gzip.decompress(body) if form == 1 else body)


def number(leaf):
    return int(re.match(r"-?\d+", leaf).group())


def cells(holder, size, smallest):
    """The values of a paletted container, by cell."""
    palette = [entry if isinstance(entry, Leaf) else
               Leaf(json.loads(entry["Name"]) + "[" + ",".join(f"{k}={json.loads(v)}" for k, v in
                                                              sorted(entry.get("Properties", {}).items())) + "]")
               for entry in holder["palette"]]
    if "data" not in holder or len(palette) == 1:
        return [palette[0]] * size
    words = [int(v) & 0xFFFFFFFFFFFFFFFF for v in holder["data"][3:-1].split(",")]
    bits = max(smallest, (len(palette) - 1).bit_length())
    mask, out = (1 << bits) - 1, []
    for word in words:
        for shift in range(0, 64 // bits * bits, bits):
            out.append(palette[word >> shift & mask])
    return out[:size]


def own_name(a, b):
    """The field that names the entries of two unordered lists, such as the id of an attribute."""
    if isinstance(a, list) and isinstance(b, list) and a and b and all(isinstance(e, dict) for e in [*a, *b]):
        for name in ("UUID", "Slot", "Name", "id", "type"):
            for side in (a, b):
                names = [e.get(name) for e in side]
                if None in names or len(set(names)) != len(names):
                    break
            else:
                return name
    return None


class Report:
    def __init__(self, skip):
        self.skip, self.found = skip, collections.defaultdict(list)

    def note(self, place, field, before, after):
        field = re.sub(r"\[\d+\]", "[]", field)
        if any(fnmatch.fnmatchcase(field, pattern) for pattern in self.skip):
            return
        what = "gone" if after is None else "new" if before is None else "changed"
        self.found[what, field].append((place, before, after))

    def tags(self, place, field, a, b):
        if a == b and type(a) is type(b):
            return
        if isinstance(a, dict) and isinstance(b, dict):
            for key in [*a, *(k for k in b if k not in a)]:
                self.tags(place, f"{field}.{key}", a.get(key), b.get(key))
        elif (name := own_name(a, b)):
            for where, x, y in self.keyed("", field, a, b, lambda entry: entry[name]):
                self.tags(f"{place}{where}", f"{field}[]", x, y)
        elif isinstance(a, list) and isinstance(b, list) and len(a) == len(b):
            for i, (x, y) in enumerate(zip(a, b)):
                self.tags(place, f"{field}[{i}]", x, y)
        else:
            self.note(place, field, a, b)

    def keyed(self, place, field, a, b, key):
        """Lists whose entries have a name of their own."""
        def table(entries):
            out = {}
            for i, entry in enumerate(entries or []):
                name = key(entry)
                while name in out:
                    name = f"{name}'"
                out[name] = entry
            return out
        a, b = table(a), table(b)
        for name in [*a, *(k for k in b if k not in a)]:
            yield f"{place} {name}".strip() if place else f" {name}", a.get(name), b.get(name)


def entity_key(entity):
    return f"{entity.get('id', '?')} {entity.get('UUID', '?')}"


def entities(report, place, a, b):
    for where, x, y in report.keyed(place, "entity", a, b, entity_key):
        kind = json.loads((x or y).get("id", '"?"')).removeprefix("minecraft:")
        if x is None or y is None:
            report.note(where, f"entity {kind}", x, y)
            continue
        x, y = dict(x), dict(y)
        entities(report, where, x.pop("Passengers", []), y.pop("Passengers", []))
        report.tags(where, f"{kind}", x, y)


def spot(entry):
    return " ".join(entry.get(k, "?") for k in "xyz")


def chunk(report, place, a, b):
    a, b = dict(a), dict(b)
    for where, x, y in report.keyed(place, "", a.pop("block_entities", []), b.pop("block_entities", []), spot):
        kind = json.loads((x or y).get("id", '"?"')).removeprefix("minecraft:")
        report.tags(where, f"block entity {kind}", x, y)
    for name in ("block_ticks", "fluid_ticks"):
        for where, x, y in report.keyed(place, "", a.pop(name, []), b.pop(name, []), lambda t: f"{t['i']} {spot(t)}"):
            report.tags(where, name, x, y)
    for where, x, y in report.keyed(place, "", a.pop("sections", []), b.pop("sections", []), lambda s: "section " + s["Y"]):
        x, y = dict(x or {}), dict(y or {})
        for name, size, smallest in (("block_states", 4096, 4), ("biomes", 64, 1)):
            p, q = x.pop(name, None), y.pop(name, None)
            if p is None or q is None:
                if p != q:
                    report.note(where, f"section.{name}", p and "...", q and "...")
                continue
            for i, (u, v) in enumerate(zip(cells(p, size, smallest), cells(q, size, smallest))):
                if u != v:
                    report.note(f"{where} cell {i}", f"section.{name}", u, v)
        report.tags(where, "section", x, y)
    report.tags(place, "chunk", a, b)


def regions(root, folder):
    out = {}
    for path in sorted((root / folder).glob("r.*.mca")):
        if path.stat().st_size:
            for body in region(path):
                if "Position" in body:
                    out[body["Position"]] = body
                elif "xPos" in body:
                    out[f"{body['xPos']} {body['zPos']}"] = body
                else:
                    out[f"{path.stem} #{len(out)}"] = body
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path)
    parser.add_argument("--skip", action="append", default=[], help="a field pattern to leave out")
    parser.add_argument("--limit", type=int, default=3, help="places shown per field")
    parser.add_argument("--width", type=int, default=160)
    parser.add_argument("--full", action="store_true", help="also compare chunks that are not full")
    parser.add_argument("--part", choices=["files", "region", "entities", "poi"], action="append")
    args = parser.parse_args()
    parts = args.part or ["files", "region", "entities", "poi"]
    report = Report(args.skip)
    for name, folder in FOLDERS.items():
        for part in ("region", "entities", "poi"):
            if part not in parts:
                continue
            a, b = regions(args.before / folder, part), regions(args.after / folder, part)
            for key in [*a, *(k for k in b if k not in a)]:
                x, y, place = a.get(key), b.get(key), f"{name} {part} {key}"
                if part == "region" and not args.full and x and x.get("Status") != '"minecraft:full"':
                    continue
                if x is None or y is None:
                    empty = part == "entities" and not (x or y).get("Entities")
                    if not empty:
                        report.note(place, f"{part} record" + ("" if args.full or part != "region" else
                                                               f" {(x or y).get('Status')}"), x and "...", y and "...")
                elif part == "region":
                    chunk(report, place, x, y)
                elif part == "entities":
                    entities(report, place, x.pop("Entities", []), y.pop("Entities", []))
                    report.tags(place, "entity chunk", x, y)
                else:
                    report.tags(place, "poi", x, y)
    if "files" in parts:
        def files(root):
            found = {}
            for path in sorted(root.rglob("*")):
                name = path.relative_to(root).as_posix()
                if path.suffix in (".dat", ".json") and path.is_file() and not name.startswith("datapacks/"):
                    found[name] = path
            return found
        a, b = files(args.before), files(args.after)
        for name in sorted({*a, *b}):
            kind = re.sub(r"[0-9a-f]{8}-[0-9a-f-]{27}", "<player>", name)
            if name not in a or name not in b:
                report.note(name, f"file {kind}", a.get(name) and "...", b.get(name) and "...")
            elif name.endswith(".json"):
                report.tags(name, kind, json.loads(a[name].read_text()), json.loads(b[name].read_text()))
            else:
                report.tags(name, kind, read_file(a[name]), read_file(b[name]))
    total = 0
    for (what, field), places in sorted(report.found.items(), key=lambda p: (p[0][1], p[0][0])):
        total += len(places)
        print(f"{what} {field} x{len(places)}")
        for place, before, after in places[:args.limit]:
            show = lambda v: "-" if v is None else (json.dumps(v, ensure_ascii=False) if not isinstance(v, str) else v)[:args.width]
            print(f"    {place[:110]}: {show(before)} -> {show(after)}")
    print(f"{total} differences in {len(report.found)} fields")
    return 1 if total else 0


if __name__ == "__main__":
    sys.exit(main())
