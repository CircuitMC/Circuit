#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Writes an official recording as a test fixture, without what only concerns the run.

    recording_fixture.py <recordings>/official/<version>/<topic>/<name>.jsonl > tests/fixtures/probes/<topic>/<name>-<version>.jsonl
    recording_fixture.py --talk <recordings>/official/<version>/commands/talk_<name>.jsonl > tests/fixtures/commands/<name>-<version>.txt

The first form keeps one JSON object per case, {"case": ..., "value": ...}, after a line that names the probe, its
revision and the version. The second one is a conversation for tests/view/command_exchange.hpp.
"""
import json
import sys


def rows(path):
    with open(path, encoding="utf-8") as lines:
        found = [json.loads(line) for line in lines]
    if found[-1]["record"] != "end":
        sys.exit(f"{path}: the recording is incomplete")
    if bad := [row["case"] for row in found if row["record"] == "case" and row["status"] not in ("observed", "not-applicable")]:
        sys.exit(f"{path}: no observation of {', '.join(bad)}")
    return found[0], [row for row in found if row["record"] == "case" and row["status"] == "observed"]


def main():
    talk = sys.argv[1] == "--talk"
    header, cases = rows(sys.argv[2 if talk else 1])
    if talk:
        print(f"# {header['probe']}, Java {header['version']}, official server; tools/probe/recording_fixture.py writes this file.")
    else:
        print(json.dumps({key: header[key] for key in ("probe", "revision", "version")}))
    for row in cases:
        if talk:
            print(f"# {row['case']}")
            quiet = False   # nobody compares the answers to "~"
            for line in row["value"]:
                quiet = line.startswith("~") or quiet and line.startswith("<")
                if not (quiet and line.startswith("<")):
                    print(line)
        else:
            print(json.dumps({"case": row["case"], "value": row["value"]}, ensure_ascii=False))


main()
