#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Writes official recordings of blocks/clicking_* as the fixture of tests/view/click_cases.cpp.

    clicking_fixture.py <recordings>/official/<version>/blocks ... > tests/fixtures/clicks/clicks.txt

One line per click, fields separated by tabs: the versions, name, mode, whether the player sneaks and is hungry, face,
cursor, item, clicked state, cells around it that are not the usual stone (a 3x3 floor and the block behind), what else the
scene has (";;" between: "dig <cell>" for mining in place of the click, "summon <kind> <cell> [data]", "guest <mode> <cell>",
"difficulty <name>"); then what happened: cells, inventory, data of the block, menu, sounds,
entities, stacks on the ground, text shown, food, and what a bystander hears ("=": the same). A sound is its name,
category, volume and pitch; the pitch is "~" when the servers draw it.
"""
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from probekit.clicking import cases_of, scene_of   # noqa: E402
from probekit.placing import FACES, STEPS   # noqa: E402
from probekit.recording import read   # noqa: E402

TOPIC = Path(__file__).resolve().parent / "topics/blocks"
MODES = ("survival", "creative", "adventure", "spectator")


class Every:
    def __contains__(self, name):
        return True


# Fields of a block's own data that name it or its place, or that only count time.
UNSAID = {"id": None, "x": None, "y": None, "z": None, "components": "{}", "Delay": None, "CookingTimes": None, "SpawnData": '{"entity":{}}',
          "ticks_since_song_started": None}


def canonical(text, unsaid=()):
    """SNBT with sorted keys and without spaces, without the fields of the outer compound that `unsaid` names."""
    at = 0

    def skip():
        nonlocal at
        while at < len(text) and text[at] in " \n":
            at += 1

    def token():
        nonlocal at
        skip()
        if text[at] in "\"'":
            quote, start = text[at], at
            at += 1
            while text[at] != quote:
                at += 2 if text[at] == "\\" else 1
            at += 1
            return json.dumps(re.sub(r"\\(.)", r"\1", text[start + 1:at - 1]), ensure_ascii=False)
        start = at
        while at < len(text) and text[at] not in ",:{}[]; ":
            at += 1
        return text[start:at]

    def fields():
        nonlocal at
        parts = []
        skip()
        at += 1
        while skip() or text[at] != "}":
            key = token()
            key = json.loads(key) if key.startswith('"') else key
            skip()
            at += 1
            parts.append((key, value()))
            skip()
            if text[at] == ",":
                at += 1
        at += 1
        return sorted(parts)

    def value():
        nonlocal at
        skip()
        if text[at] not in "{[":
            return token()
        if text[at] == "{":
            return "{" + ",".join(f"{json.dumps(key)}:{part}" for key, part in fields()) + "}"
        at += 1
        kind = text[at:at + 2] if re.match(r"[BIL];", text[at:]) else ""
        at += len(kind)
        parts = []
        while skip() or text[at] != "]":
            parts.append(value())
            skip()
            if text[at] == ",":
                at += 1
        at += 1
        return "[" + kind + ",".join(parts) + "]"

    try:
        if unsaid and text.startswith("{"):
            outer = [(key, part) for key, part in fields() if key not in unsaid or unsaid[key] not in (None, part)]
            return "{" + ",".join(f"{json.dumps(key)}:{part}" for key, part in outer) + "}"
        return value()
    except IndexError:
        raise ValueError(f"not SNBT: {text}") from None


def data_of(value):
    return canonical(value, UNSAID) if value is not None and value.startswith("{") else ""


def flowing(state):
    return re.fullmatch(r"water\[level=\d*[1-9]\d*\]|water\[level=1[0-5]\]", state) is not None


def apart(witness, heard, menu, state):
    """What the bystander hears of the click alone: the client closes a menu at once, a lid's count is told again every
    five ticks, a spawner and a full composter have ticks of their own, and a mob may call twice."""
    out = [sound for sound in witness if not (menu and (sound == "action 1 0" or re.search(r"\.close ", sound)))]
    if menu:
        out = [sound for sound in out if sound != "action 1 1"] + ["action 1 1"] * heard.count("action 1 1")
    if state.startswith("spawner"):
        out = [sound for sound in out if sound != "action 1 0"]
    if state == "composter[level=7]":
        out = [sound for sound in out if not sound.startswith("block.composter.ready")]
    calls = [sound for sound in out if ".ambient " in sound]
    return [sound for sound in out if ".ambient " not in sound] + calls[:1]


def lines(source):
    """{label: (what is done, what happens)} of one version."""
    out = {}
    for probe in ("clicking_hand", "clicking_items", "clicking_operator", "clicking_notes", "clicking_contents", "clicking_keepsakes", "clicking_bodies",
                  "clicking_digs", "clicking_pops"):
        recording, data = read(Path(source) / f"{probe}.jsonl"), json.loads((TOPIC / f"{probe}.json").read_text(encoding="utf-8"))
        if recording.failure:
            sys.exit(f"{source}/{probe}: {recording.failure}")
        settings = data["defaults"]

        def part(label, name):
            row = recording.rows.get((f"{label}: {name}", 0))
            return row.get("value") if row else None

        for label, state, item, case in cases_of(data, Every(), Every()):
            row = recording.rows.get((label, 0))
            if not row or "value" not in row or "scene" in row["value"]:
                continue
            if "on short_grass" in label and "waterlogged=true]" in label:
                continue   # the water of the other chest may come first
            value, (cells, own) = row["value"], scene_of(settings, state, case)
            face = case.get("face", "south")
            cursor = case.get("cursor", [.5 + step / 2 for step in STEPS[face]])
            usual = {(0, 0, -1): "stone"} | {(dx, -1, dz): "stone" for dx in (-1, 0, 1) for dz in (-1, 0, 1)}
            around = ";;".join(f"{' '.join(map(str, place))}={other}" for place, other in cells.items() if usual.get(place) != other)
            flags = "".join(letter for letter, on in (("s", case.get("sneak")), ("h", case.get("hungry")), ("o", settings.get("operator"))) if on)
            asides = [f"dig {case['dig']}"] if "dig" in case else []
            asides += [f"summon {one}" for one in case.get("summon", [])] + [f"{key} {case[key]}" for key in ("guest", "difficulty") if key in case]
            held = settings["items"].get(item, item) if item != "hand" else ""
            done = [str(MODES.index(case.get("mode", "survival"))), flags, str(FACES.index(face)), " ".join(map(str, cursor)), held, own, around, ";;".join(asides)]
            if "dig" in case and own.startswith(("piston", "sugar_cane", "glow_lichen", "sculk_vein", "resin_clump")):
                continue   # a piston draws back by itself, and the others find no hold in the scene
            changed = ";;".join(f"{place}={now}" for place, now in value["cells"].items() if not flowing(now))
            happened = [changed, canonical(part(label, "carried") or "[]"), data_of(part(label, "data")), value.get("menu", ""),
                        value.get("heard", []), ";".join(value.get("entities", [])),
                        ";".join(sorted(map(canonical, [] if "item there" in label else part(label, "drops") or []))), ";".join(value.get("shown", [])), str(value.get("food", "")), value.get("witness", [])]
            if own.startswith("spawner") or item.startswith("spawner"):
                happened[4], happened[9] = ([sound for sound in happened[who] if sound != "action 1 0"] for who in (4, 9))
            # What the creatures there say, water that splashes and an empty sound are not the click's.
            stray = ("intentionally_empty", ".ambient ", "generic.splash") if case.get("summon") or "dig" in case else ("intentionally_empty", "iron_golem.hurt")
            for who in (4, 9):
                happened[who] = [sound for sound in happened[who] if not any(one in sound for one in stray)]
            if own.startswith("moving_piston") and "dig" in case:
                continue
            happened[9] = apart(happened[9], happened[4], "menu" in value, own)
            out[label] = done, happened
    return out


def drawn(versions):
    """The sounds whose pitch differs between recordings of the same click."""
    pitches, out = {}, set()
    for found in versions.values():
        for label, (_, happened) in found.items():
            for who in (4, 9):
                for sound in happened[who]:
                    name, _, pitch = sound.rpartition(" ")
                    if not name.startswith(("event", "action")) and (".ambient " in name or pitches.setdefault((label, who, name), pitch) != pitch):
                        out.add(name)
    return out


def main():
    sources = sys.argv[1:]
    versions = {Path(source).parent.name: lines(source) for source in sources}
    random = drawn(versions)

    def told(sounds):
        return ";".join(sorted(name + " ~" if name in random else sound for sound in sounds for name in [sound.rpartition(" ")[0]]))

    for found in versions.values():
        for _, happened in found.values():
            heard, witness = told(happened[4]), told(happened[9])
            happened[4], happened[9] = heard, "=" if heard == witness else witness
    print("# What a player's click on a block does on the official servers; tools/probe/clicking_fixture.py writes this file.")
    for label in dict.fromkeys(label for found in versions.values() for label in found):
        groups = {}
        for version, found in versions.items():
            if label in found:
                groups.setdefault(json.dumps(found[label]), []).append(version)
        for text, where in groups.items():
            done, happened = json.loads(text)
            print("\t".join([" ".join(where), label, *done, *happened]))


if __name__ == "__main__":
    main()
