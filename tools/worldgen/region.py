# SPDX-License-Identifier: AGPL-3.0-only
"""Read NBT, region files and the chunk fields the world comparison needs."""
import gzip
import struct
import zlib
from pathlib import Path

_SCALARS = {1: ">b", 2: ">h", 3: ">i", 4: ">q", 5: ">f", 6: ">d"}


class _Reader:
    def __init__(self, data):
        self.data = data
        self.at = 0

    def number(self, form):
        size = struct.calcsize(form)
        value = struct.unpack_from(form, self.data, self.at)[0]
        self.at += size
        return value

    def text(self):
        size = self.number(">H")
        raw = self.data[self.at:self.at + size]
        self.at += size
        return raw.decode("utf-8", "surrogatepass") if b"\xc0" not in raw else raw.decode("utf-8", "replace")

    def array(self, code, width):
        count = self.number(">i")
        value = struct.unpack_from(f">{count}{code}", self.data, self.at)
        self.at += count * width
        return value

    def value(self, kind):
        if kind in _SCALARS:
            return self.number(_SCALARS[kind])
        if kind == 7:
            return self.array("b", 1)
        if kind == 8:
            return self.text()
        if kind == 9:
            element = self.data[self.at]
            self.at += 1
            return [self.value(element) for _ in range(self.number(">i"))]
        if kind == 10:
            result = {}
            while True:
                element = self.data[self.at]
                self.at += 1
                if not element:
                    return result
                name = self.text()
                result[name] = self.value(element)
        if kind == 11:
            return self.array("i", 4)
        if kind == 12:
            return self.array("q", 8)
        raise ValueError(f"unknown NBT type {kind}")


def parse(data):
    """The root compound of an uncompressed NBT document."""
    reader = _Reader(data)
    kind = data[0]
    reader.at = 1
    reader.text()
    return reader.value(kind)


def load(path):
    data = Path(path).read_bytes()
    return parse(gzip.decompress(data) if data[:2] == b"\x1f\x8b" else data)


class World:
    """The region files of one dimension: `folder` is region, entities or poi."""

    def __init__(self, root):
        self.root = Path(root)

    def columns(self, folder="region"):
        for path in sorted((self.root / folder).glob("r.*.mca")):
            data = path.read_bytes()
            if len(data) < 8192:
                continue
            for slot in range(1024):
                entry = struct.unpack_from(">I", data, slot * 4)[0]
                if not entry:
                    continue
                start = (entry >> 8) * 4096
                size, form = struct.unpack_from(">IB", data, start)
                body = data[start + 5:start + 4 + size]
                if form == 2:
                    body = zlib.decompress(body)
                elif form == 1:
                    body = gzip.decompress(body)
                elif form != 3:
                    raise ValueError(f"{path}: compression {form}")
                root = parse(body)
                if "xPos" in root:
                    yield (root["xPos"], root["zPos"]), root
                else:
                    yield tuple(root["Position"]), root


def state_name(entry):
    name = entry["Name"].removeprefix("minecraft:")
    properties = entry.get("Properties")
    if not properties:
        return name
    return name + "[" + ",".join(f"{k}={properties[k]}" for k in sorted(properties)) + "]"


def unpack(words, bits, count):
    """Entries that never straddle two longs, lowest bits first."""
    per_word = 64 // bits
    mask = (1 << bits) - 1
    out = []
    shifts = range(0, per_word * bits, bits)
    for word in words:
        word &= 0xFFFFFFFFFFFFFFFF
        out += [(word >> s) & mask for s in shifts]
    return out[:count]


def section_states(section):
    """(palette of state names, 4096 indices or None for a uniform section)."""
    states = section["block_states"]
    palette = [state_name(e) for e in states["palette"]]
    if "data" not in states:
        return palette, None
    bits = max(4, (len(palette) - 1).bit_length())
    return palette, unpack(states["data"], bits, 4096)


def section_biomes(section):
    biomes = section["biomes"]
    palette = [b.removeprefix("minecraft:") for b in biomes["palette"]]
    if "data" not in biomes:
        return palette, None
    return palette, unpack(biomes["data"], (len(palette) - 1).bit_length(), 64)
