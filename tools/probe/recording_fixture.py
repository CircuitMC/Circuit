#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Writes an official recording as a test fixture, without what only concerns the run.

    recording_fixture.py <recordings>/official/<version>/<topic>/<name>.jsonl > tests/fixtures/probes/<topic>/<name>-<version>.jsonl
    recording_fixture.py --talk <recordings>/official/<version>/commands/talk_<name>.jsonl > tests/fixtures/commands/<name>-<version>.txt
    recording_fixture.py --said <recordings>/official/<version>/commands/<name>.jsonl > tests/fixtures/commands/<name>-<version>.txt
    recording_fixture.py --crowd <recordings>/official/<version>/creatures/crowding.jsonl > tests/fixtures/behavior/crowding-<version>.txt
    recording_fixture.py --gear <recordings>/official/<version>/creatures/gear_choice.jsonl > tests/fixtures/behavior/gear_choice-<version>.txt
    recording_fixture.py --packs topics/commands/talk_<name>.json <version> tests/fixtures/commands/<name>

The first form keeps one JSON object per case, {"case": ..., "value": ...}, after a line that names the probe, its
revision and the version. The second one is a conversation for tests/view/command_exchange.hpp;
the third is the same for probes that use probekit/exchange.py, with what the first player saw;
the fourth has, for what each creature holds or wears, the offers that it takes; the last
writes the data packs with which a conversation begins, for every version.
"""
import json
import re
import sys
from pathlib import Path

from probekit import versions
from probekit.server import write_pack
from probekit.talk import UNTOUCHED, snbt


def rows(path):
    with open(path, encoding="utf-8") as lines:
        found = [json.loads(line) for line in lines]
    if found[-1]["record"] != "end" or not found[-1].get("complete"):
        sys.exit(f"{path}: the recording is incomplete")
    if bad := [row["case"] for row in found if row["record"] == "case" and row["status"] not in ("observed", "not-applicable")]:
        sys.exit(f"{path}: no observation of {', '.join(bad)}")
    return found[0], [row for row in found if row["record"] == "case" and row["status"] == "observed"]


def packs(probe, version, root):
    data = json.loads((Path(__file__).resolve().parent / probe).read_text(encoding="utf-8"))
    formats = [description.pack_formats["data"] for description in versions.load().values()]
    for name, files in data["defaults"]["packs"].items():
        meta = {"pack": {"pack_format": min(formats), "supported_formats": [min(formats), max(formats)], "description": name}}
        write_pack(Path(root) / name, name, versions.load()[version], {**files, "pack.mcmeta": meta})


def said(value, player="alice"):
    """The commands of nested exchanges, in order, as lines of a conversation."""
    if isinstance(value, list):
        for item in value:
            yield from said(item, player)
    elif isinstance(value, dict) and "command" in value and "messages" in value:
        scores = [int(re.search(r"has (-?\d+) \[", " ".join(line)).group(1)) for line in value["scores"].values()] if value.get("scores") else None
        yield ("> " if scores else ": ") + value["command"]
        if scores:
            yield "= -" if scores == [UNTOUCHED] * 2 else f"= {scores[1]} {scores[0]}"
        for packet, data in value["messages"].get(player, ()):
            if packet == "system_chat" and not data["isActionBar"]:
                yield "< " + snbt(data["content"])
    elif isinstance(value, dict):
        for item in value.values():
            yield from said(item, player)


def is_item(stack, text):
    """Whether a saved stack is the item of a command argument such as iron_sword[enchantments={unbreaking:1}]."""
    name, _, extra = text.rstrip("]").partition("[")
    if not stack or stack["id"] != f"minecraft:{name}":
        return False
    has = json.dumps(stack.get("components", {})).replace("minecraft:", "").replace('"levels": ', "")
    marks = re.findall(r"[a-z_]+", has)
    return sorted(set(marks)) == sorted(set(re.findall(r"[a-z_]+", extra))) and re.findall(r"\d+", has) == re.findall(r"\d+", extra)


def gear(path):
    header, cases = rows(path)
    print(f"# {header['probe']}, Java {header['version']}, revision {header['revision']}, official server;")
    print("# tools/probe/recording_fixture.py --gear writes this file.")
    print("# case: who, and the slot of what it has. offers: items at its feet, one at a time.")
    print("# has: what it had (- for nothing), then the offers that it took; @hand marks those that")
    print("# went to the main hand although they belong elsewhere.")
    for row in cases:
        if "pairs" not in row["value"]:
            continue
        taken = {}
        offers = list(dict.fromkeys(offer for _, offer, _ in row["value"]["pairs"]))
        for held, offer, found in row["value"]["pairs"]:
            body = next(each for each in found if each["kind"] != "item")
            takes = taken.setdefault(held, [])
            if not body.get("PersistenceRequired"):
                continue
            worn = body["equipment"] if "equipment" in body else dict(zip(
                ("mainhand", "offhand", "feet", "legs", "chest", "head"), body.get("HandItems", []) + body.get("ArmorItems", [])))
            at = {name for name, stack in worn.items() if is_item(stack, offer)}
            # A hand that has the offer while its own place has not, or had the same before.
            takes.append(offer + ("@hand" if "mainhand" in at and row["case"].split()[1] != "weapons" and "iron_sword" not in offer
                                  and "bow" not in offer and (at == {"mainhand"} or held == offer) else ""))
        print(f"case {row['case']}")
        print("offers", *offers)
        for held, takes in taken.items():
            print("has", held or "-", *takes)


def crowd(path):
    """Pairs and groups without own movement, 60 blocks higher than recorded."""
    header, cases = rows(path)
    print(f"# {header['probe']}, Java {header['version']}, revision {header['revision']}, official server;")
    print("# tools/probe/recording_fixture.py --crowd writes this file.")
    print("# body: name, kind, where it starts and its data. at: turn, place and velocity after it.")
    for row in cases:
        value = row["value"]
        if "bodies" not in value or any(word in row["case"] for word in ("others", "slime", "water", "sleeper", "player")):
            continue
        turns = (1, 2, 3, 10) if row["case"].startswith("groups") else (2,)
        print("case", row["case"])
        for line in value["built"]:
            words = line.removeprefix("?").split(" ")
            for i in (2, 5) if words[0] == "fill" else (2,):
                words[i] = str(int(words[i]) + 60)
            print("set", *words)
        # What pushes a body inside a shulker is not known. Carts have a rule of their own.
        other = {name[1:] for name, (kind, *_) in value["bodies"].items()
                 if kind == "minecart" or kind == "shulker" and row["case"] == "conditions"}
        for name, (kind, data, x, y, z) in value["bodies"].items():
            if name[1:] in other:
                continue
            if name not in value:   # a dying body has no frames
                print("body", name, kind, x, y + 60, z, "{" + data + "}")
                continue
            at = {}
            for turn in (0, *turns):
                known = [frame for frame in value[name] if frame[0] <= turn]
                at[turn] = [known[-1][1], known[-1][2] + 60, *known[-1][3:]]
            print("body", name, kind, *at[0][:3], "{" + data + "}")
            for turn in turns:
                print("at", turn, *at[turn])


def main():
    if sys.argv[1] == "--crowd":
        crowd(sys.argv[2])
        return
    if sys.argv[1] == "--gear":
        gear(sys.argv[2])
        return
    if sys.argv[1] == "--packs":
        packs(*sys.argv[2:])
        return
    exchange = sys.argv[1] == "--said"
    talk = exchange or sys.argv[1] == "--talk"
    header, cases = rows(sys.argv[2 if talk else 1])
    if talk:
        print(f"# {header['probe']}, Java {header['version']}, official server; tools/probe/recording_fixture.py writes this file.")
    else:
        print(json.dumps({key: header[key] for key in ("probe", "revision", "version")}))
    for row in cases:
        if talk:
            print(f"# {row['case']}")
            quiet = False   # nobody compares the answers to "~"
            for line in said(row["value"]) if exchange else row["value"]:
                quiet = line.startswith("~") or quiet and line.startswith("<")
                if not (quiet and line.startswith("<")):
                    print(line)
        else:
            print(json.dumps({"case": row["case"], "value": row["value"]}, ensure_ascii=False))


if __name__ == "__main__":
    main()
