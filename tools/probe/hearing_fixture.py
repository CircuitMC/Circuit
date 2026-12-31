#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Writes official recordings of blocks/hearing as the fixture of tests/view/click_cases.cpp.

    hearing_fixture.py <recordings>/official/<version>/blocks ... > tests/fixtures/clicks/hearing.txt

Fields are separated by tabs. "scene": number, clicked cell, face, cells. "put": versions, item, scene, what a
bystander hears. "power", "press" and "tread": versions, block, what both hear first and in the end, and of a button
what the player who presses it hears. A drawn pitch is "~".
"""
import json
import re
import sys
from pathlib import Path

SETTINGS = json.loads((Path(__file__).resolve().parent / "topics/blocks/hearing.json").read_text(encoding="utf-8"))["defaults"]


def told(lines, drawn=False):
    # A dried ghast's own sound comes with an empty one, which nobody hears.
    lines = [line for line in lines if not line.startswith(("event", "action", "intentionally_empty"))]
    return ";".join(sorted(re.sub(r"\S+$", "~", line) if drawn else line for line in lines))


def lines_of(source):
    out = {}
    for line in (Path(source) / "hearing.jsonl").read_text(encoding="utf-8").splitlines():
        row = json.loads(line)
        if row["record"] != "case" or "value" not in row:
            continue
        (kind, name), value = row["case"].split(" ", 1), row["value"]
        if kind == "put":
            if value["scene"] is not None:
                out[kind, name] = [str(value["scene"]), told(value["witness"])]
            continue
        # The two clients answer in turn, so what one hears late belongs to the step before.
        sounds = sorted({line for step in value for line in step["witness"] + step["heard"]})
        first = [line for line in sounds if re.search(r"\.(open|click_on) ", line)]
        last = [line for line in sounds if re.search(r"\.(close|click_off) ", line)]
        out[kind, name] = [told(first, kind == "power"), told(last, kind == "power")]
    return out


def main():
    versions = {Path(source).parent.name: lines_of(source) for source in sys.argv[1:]}
    print("# What is heard of blocks on the official servers; tools/probe/hearing_fixture.py writes this file.")
    for number, scene in enumerate(SETTINGS["scenes"]):
        print("\t".join(["scene", str(number), scene["click"], scene["face"], ";;".join(f"{at}={state}" for at, state in scene["cells"].items())]))
    for key in dict.fromkeys(key for found in versions.values() for key in found):
        groups = {}
        for version, found in versions.items():
            if key in found:
                groups.setdefault(tuple(found[key]), []).append(version)
        for value, where in groups.items():
            print("\t".join([key[0], " ".join(where), key[1], *value]))


main()
