#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Writes tests/fixtures/clicks/setting.txt from recordings of the probe
blocks/setting: setting_fixture.py <version>=<recording>=<blocks report> ...

One line for each block and scene in which the state differs from the block's
default state or other cells changed too: versions, scene, block, state,
others. Every other pair a recording holds left the default state."""
import json, re, sys

SKIPPED = {"in water"}  # still water from the scene before runs into the cell
KIND, BESIDE = "between its kind", ("0 0 -1", "1 0 0")
# Blocks whose neighbors of the same kind had not come to rest: they fall, melt or pulse.
LATER = {"dragon_egg", "gray_concrete_powder", "black_concrete_powder", "frosted_ice", "observer"}


def tidy(state):
    if state is None:
        return "?"
    name, _, rest = state.partition("[")
    fields = sorted(field for field in rest.rstrip("]").split(",") if field)
    # Kelp and vines draw their age.
    if name in ("kelp", "cave_vines", "twisting_vines", "weeping_vines"):
        fields = [field for field in fields if not field.startswith("age=")]
    return name + (f"[{','.join(fields)}]" if fields else "")


def rows_of(recording, report):
    blocks = json.load(open(report))
    default = {}
    for name, block in blocks.items():
        state = next(s for s in block["states"] if s.get("default"))
        name = name.removeprefix("minecraft:")
        default[name] = tidy(name + "[" + ",".join(f"{k}={v}" for k, v in state.get("properties", {}).items()) + "]")
    rows = {}
    for line in open(recording):
        row = json.loads(line)
        if row.get("status") != "observed":
            continue
        block, scene = row["case"].split(" ", 1)
        value = row["value"]
        if scene in SKIPPED:
            continue
        others = ";".join(f"{place}={tidy(state)}" for place, state in value["others"].items()
                          if scene == KIND and place in BESIDE and block not in LATER and not state.startswith("water"))
        state = tidy(value["state"])
        if block == "daylight_detector" or (block == "frosted_ice" and state.startswith("water")):
            continue
        if state != default[block] or others:
            rows[scene, block] = (state, others)
    return rows


def main():
    versions = {}
    for argument in sys.argv[1:]:
        version, recording, report = argument.split("=")
        versions[version] = rows_of(recording, report)
    print("# What /setblock makes of each block's default state, as tools/probe/setting_fixture.py writes it.")
    for key in sorted(set().union(*versions.values())):
        by_result = {}
        for version, rows in versions.items():
            by_result.setdefault(rows.get(key), []).append(version)
        for result, where in by_result.items():
            if result:
                print("\t".join((",".join(where), *key, *result)))


main()
