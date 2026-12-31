# SPDX-License-Identifier: AGPL-3.0-only
"""Reads NBT into plain Python values and writes what a pack's structure templates need."""
import gzip
import struct
from pathlib import Path

_NUMBERS = {1: "b", 2: "h", 3: "i", 4: "q", 5: "f", 6: "d"}
_ARRAYS = {7: "b", 11: "i", 12: "q"}


class _Reader:
    def __init__(self, data):
        self.data = data
        self.at = 0

    def take(self, layout):
        values = struct.unpack_from(">" + layout, self.data, self.at)
        self.at += struct.calcsize(">" + layout)
        return values

    def text(self):
        size, = self.take("H")
        raw = self.data[self.at:self.at + size]
        if len(raw) != size:
            raise ValueError("truncated string")
        self.at += size
        return raw.decode("utf-8", "replace")

    def value(self, kind):
        if kind in _NUMBERS:
            return self.take(_NUMBERS[kind])[0]
        if kind in _ARRAYS:
            count, = self.take("i")
            return list(self.take(f"{count}{_ARRAYS[kind]}"))
        if kind == 8:
            return self.text()
        if kind == 9:
            element, count = self.take("bi")
            if element in _NUMBERS and count > 0:
                return list(self.take(f"{count}{_NUMBERS[element]}"))
            return [self.value(element) for _ in range(count)]
        if kind == 10:
            result = {}
            while (inner := self.take("b")[0]):
                name = self.text()
                result[name] = self.value(inner)
            return result
        raise ValueError(f"unknown tag {kind}")


def parse(data):
    reader = _Reader(data)
    kind, = reader.take("b")
    reader.text()
    return reader.value(kind)


def read(path):
    data = Path(path).read_bytes()
    return parse(gzip.decompress(data) if data[:2] == b"\x1f\x8b" else data)


def _written(value):
    """(tag kind, payload). Whole numbers are ints, other numbers doubles, and booleans bytes."""
    if isinstance(value, bool):
        return 1, struct.pack(">b", value)
    if isinstance(value, int):
        return 3, struct.pack(">i", value)
    if isinstance(value, float):
        return 6, struct.pack(">d", value)
    if isinstance(value, str):
        raw = value.encode()
        return 8, struct.pack(">H", len(raw)) + raw
    if isinstance(value, list):
        parts = [_written(item) for item in value]
        if len({kind for kind, _ in parts}) > 1:
            raise ValueError("a list of several kinds")
        return 9, struct.pack(">bi", parts[0][0] if parts else 0, len(parts)) + b"".join(part for _, part in parts)
    body = b""
    for name, item in value.items():
        kind, part = _written(item)
        body += struct.pack(">b", kind) + _written(name)[1] + part
    return 10, body + b"\0"


def packed(value):
    """A compressed file with one unnamed compound."""
    return gzip.compress(b"\x0a\0\0" + _written(value)[1], mtime=0)
