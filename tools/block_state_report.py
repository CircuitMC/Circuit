#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Print block count, state count and SHA-256 of a server's blocks.json report.

The digest covers state IDs, defaults, names and properties. The report is
an independent check on Circuit's registry. It never generates game tables.
"""
from argparse import ArgumentParser
from hashlib import sha256
import json
from math import prod
from pathlib import Path
import re


def unique(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate field {key!r}")
        result[key] = value
    return result


def token(value):
    return isinstance(value, str) and re.fullmatch(r"[a-z0-9_]+", value)


def states_of(name, block):
    if not isinstance(name, str) or not re.fullmatch(r"minecraft:[a-z0-9_]+", name):
        raise ValueError(f"invalid block name {name!r}")
    if not isinstance(block, dict) or not isinstance(block.get("states"), list):
        raise ValueError(f"expected a state list for {name}")
    schema = block.get("properties", {})
    if not isinstance(schema, dict):
        raise ValueError(f"invalid property schema for {name}")
    for key, values in schema.items():
        if (not token(key) or not isinstance(values, list) or not values
                or not all(map(token, values)) or len(set(values)) != len(values)):
            raise ValueError(f"invalid property {key!r} of {name}")
    # Unique valid assignments filling this product cover the entire schema.
    if len(block["states"]) != prod(map(len, schema.values())):
        raise ValueError(f"wrong number of states for {name}")
    seen = set()
    defaults = 0
    for entry in block["states"]:
        if not isinstance(entry, dict) or entry.keys() - {"id", "properties", "default"}:
            raise ValueError(f"invalid state record for {name}")
        wire = entry.get("id")
        default = entry.get("default", False)
        if type(wire) is not int or wire < 0 or type(default) is not bool:
            raise ValueError(f"invalid state ID or default for {name}")
        defaults += default
        properties = entry.get("properties", {})
        if (not isinstance(properties, dict) or properties.keys() != schema.keys()
                or any(value not in schema[key] for key, value in properties.items())):
            raise ValueError(f"invalid property assignment for {name}")
        pattern = ",".join(f"{k}={v}" for k, v in sorted(properties.items()))
        if pattern in seen:
            raise ValueError(f"duplicate state of {name}")
        seen.add(pattern)
        yield wire, default, f"{name}[{pattern}]" if pattern else name
    if defaults != 1:
        raise ValueError(f"expected one default for {name}")


def fingerprint(blocks):
    if not isinstance(blocks, dict) or not blocks:
        raise ValueError("missing block table")
    rows = {}
    for name, block in blocks.items():
        for wire, default, notation in states_of(name, block):
            if wire in rows:
                raise ValueError(f"duplicate state ID {wire}")
            rows[wire] = f"{wire}\t{int(default)}\t{notation}\n".encode("ascii")
    if len(rows) != max(rows) + 1:
        raise ValueError("noncontiguous state IDs")
    digest = sha256()
    for wire in range(len(rows)):
        digest.update(rows[wire])
    return len(blocks), len(rows), digest.hexdigest()


def invalid_constant(value):
    raise ValueError(f"invalid JSON number {value}")


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("report", type=Path, help="path to generated/reports/blocks.json")
    args = parser.parse_args()
    try:
        with args.report.open(encoding="utf-8") as source:
            blocks = json.load(source, object_pairs_hook=unique, parse_constant=invalid_constant)
        print(*fingerprint(blocks))
    except (OSError, ValueError, RecursionError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
