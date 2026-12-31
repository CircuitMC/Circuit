#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Writes the recordings of the blocks/placing_* probes as the fixture that tests/evidence/placement_cases.cpp reads.

    placement_fixture.py <recordings>/official/<version>/blocks > scenes-<version>.txt
    placement_fixture.py <newer directory> <older directory> > scenes-<older version>-only.txt

With two directories it writes only the older version's outcomes that differ.
"""
import json
import re
import sys
from pathlib import Path

TOPIC = Path(__file__).parent / "topics" / "blocks"
FACES = ("down", "up", "north", "south", "west", "east")
FALLING = ("dragon_egg", "suspicious_gravel", "suspicious_sand")
SEA_PLANTS = ("kelp", "seagrass")
STEPS = ((0, -1, 0), (0, 1, 0), (0, 0, -1), (0, 0, 1), (-1, 0, 0), (1, 0, 0))


def load(directory):
    """The probes' items and scenes, and every recorded outcome: {(item, scene, mode): (left, cells)}."""
    scenes, blocks, counts, outcomes, version = {}, {}, {}, {}, None
    for probe in sorted(TOPIC.glob("placing_*.json")):
        settings = json.loads(probe.read_text())["defaults"]
        scenes |= settings["scenes"]
        blocks |= settings["blocks"]
        counts |= settings["counts"]
        rows = [json.loads(line) for line in (Path(directory) / f"{probe.stem}.jsonl").read_text().splitlines()]
        assert rows[-1]["record"] == "end", f"{probe.stem}: an unfinished recording"
        version = rows[0]["version"]
        for row in rows:
            if row["record"] != "case":
                continue
            assert row["status"] == "observed", row
            item, scene = row["case"].split(": ", 1)
            if item in FALLING and "itself" in scene:
                continue   # the block of the scene has fallen, or teleported, before or at the click
            if item in SEA_PLANTS and scene == "by itself":
                continue   # whether the water of the scene's own plant had fallen before the click was a race
            mode = "creative" if scene.endswith(", creative") else "survival"
            if scene == "beside water" and row["value"]["left"] == 4 and not cells(row["value"]["cells"], item, scene):
                continue   # the water washed it away before anyone looked
            outcomes[item, scene.removesuffix(", creative"), mode] = row["value"]["left"], cells(row["value"]["cells"], item, scene)
    return version, scenes, blocks, counts, outcomes


def cells(changed, item, scene):
    """The changed cells without what only follows: water that flows or rises on, drawn ages and drawn walls."""
    out = []
    for place, state in sorted(changed.items(), key=lambda entry: tuple(map(int, entry[0].split()))):
        x, y, z = map(int, place.split())
        if max(abs(x), abs(z)) > 3 or not -3 <= y <= 4 or (scene == "in bubbles" and place == "0 1 0"):
            continue   # water that left the scene, or the column above
        if scene == "beside cactus" and place == "0 0 -1" and state == "air":
            continue   # it goes a tick after something solid is put beside it
        if state.startswith(f"dead_{item}") or "vault_state=active" in state:
            continue   # the scene's own coral died in the air, its own vault saw the player
        if re.fullmatch(r"water\[level=([1-9]|1\d)\]", state) or state.startswith("bubble_column[") or state.startswith("pale_moss_carpet[bottom=false"):
            continue
        if state.startswith(("kelp[", "cave_vines[")):
            state = re.sub(r"age=\d+,?", "", state).replace(",]", "]")
        if state.startswith("pale_moss_carpet["):
            state = state.replace("tall", "low")
        out.append(f"{place}={state}")
    return ";".join(out)


def spans(numbers):
    out = []
    for number in sorted(numbers):
        if out and out[-1][1] == number - 1:
            out[-1][1] = number
        else:
            out.append([number, number])
    return " ".join(str(a) if a == b else f"{a}-{b}" for a, b in out)


def main(newer, older=None):
    version, scenes, blocks, counts, outcomes = load(newer)
    names = list(scenes)
    print("# What a click with a block item puts into the world, as the official server answered a protocol client")
    print("# (tools/probe/topics/blocks/placing_*.json; written by tools/probe/placement_fixture.py).")
    if older:
        old_version, *_, recorded = load(older)
        # What the water washed away in one of the two only says nothing of the versions.
        known = {item for item, _, _ in recorded}
        shown = {key: recorded.get(key) for key in outcomes
                 if recorded.get(key) != outcomes[key] and (key in recorded or key[1] != "beside water" or key[0] not in known)}
        assert all(key in outcomes or key[1] == "beside water" for key in recorded)
        print(f"# Java Edition {old_version}: the outcomes that differ from scenes-{version}.txt. `skip`: no such item or block.")
    else:
        shown = outcomes
        print(f"# Java Edition {version}.")
        print("# scene|name|yaw pitch|how|clicked cell, face, cursor|cells around the target 0 0 0|")
        print("# item|name|its block|the property that counts pieces, then put|mode|items left of 5 (of 1 bucket)|changed cells|scenes.")
        print("# Water that flows or rises on afterwards, the ages of vines and kelp, and the walls above a pale moss carpet, which are")
        print("# drawn, are left out; such a carpet's own walls are written low.")
        for name, scene in scenes.items():
            step = STEPS[FACES.index(scene["face"])]
            cursor = scene.get("cursor", [.5 + part / 2 for part in step])
            how = "sneaking" if scene.get("sneak") else "item" if scene.get("item") else ""
            # The command that put a chorus plant down joined it to the end stone below; the test's does not.
            around = ";".join(f"{place}={state}" + ("[down=true]" if state == "chorus_plant" else "") for place, state in scene["cells"].items())
            print(f"scene|{name}|{scene.get('yaw', 180)} {scene.get('pitch', 30)}|{how}|{scene['click']} {FACES.index(scene['face'])} "
                  f"{' '.join(f'{part:g}' for part in cursor)}|{around}|")
    for item in dict.fromkeys(key[0] for key in shown):
        print(f"item|{item}" + ("" if older else f"|{blocks.get(item, item)}|{counts.get(item, '')}"))
        grouped = {}
        for (name, scene, mode), outcome in shown.items():
            if name == item:
                grouped.setdefault((mode, outcome), []).append(names.index(scene))
        for (mode, outcome), numbers in grouped.items():
            print(f"skip|{mode}|||{spans(numbers)}" if outcome is None else f"put|{mode}|{outcome[0]}|{outcome[1]}|{spans(numbers)}")


if __name__ == "__main__":
    main(*sys.argv[1:])
