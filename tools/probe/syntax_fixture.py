#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Writes the recordings of commands/talk_syntax as tests/fixtures/commands/syntax.txt, read by tests/view/syntax_cases.cpp.

    syntax_fixture.py <recording of the older version> <recording of the newer version> > tests/fixtures/commands/syntax.txt

A line is a command as JSON text, then for each version the reason, its arguments and the character at which the command
stops, all separated by tabs. "=" in the second column says that both answers are the same, "." that the version was not
asked. A reply that does not explain a refusal is written as "?".
"""
import json
import re
import sys

from recording_fixture import rows

REASON = re.compile(r'^\{color:"red",extra:\[\{translate:"([^"]+)"(?:,with:\[(.*)\])?\}\],text:""\}$')
TAIL = re.compile(r'\{color:"red",text:("(?:[^"\\]|\\.)*"),underlined:1b\}')


def answer(command, replies):
    """The reason, its arguments and the cursor of one refusal."""
    found = REASON.match(replies[0]) if replies else None
    if not found:
        return "?"
    at = "-"
    if len(replies) > 1:
        tail = TAIL.search(replies[1])
        at = len(command) - (len(json.loads(tail.group(1))) if tail else 0)
    return f"{found.group(1)}\t{found.group(2) or ''}\t{at}"


def read(path):
    asked = {}
    for row in rows(path)[1]:
        command, heard = None, []
        for line in [*row["value"], "# end"]:
            if line[0] == "<":
                heard.append(line[2:])
                continue
            if command is not None:
                asked.setdefault(command, answer(command, heard))
            command, heard = line[2:] if line[0] == ">" else None, []
    return asked


def main():
    old, new = map(read, sys.argv[1:])
    print("# commands/talk_syntax, official servers; tools/probe/syntax_fixture.py writes this file.")
    for command in dict.fromkeys([*old, *new]):
        first, second = old.get(command, "."), new.get(command, ".")
        print(json.dumps(command, ensure_ascii=False), *([first, "="] if first == second else [first, second]), sep="\t")


if __name__ == "__main__":
    main()
