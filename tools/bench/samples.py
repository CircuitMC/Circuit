#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Shares of the CPU time from the stacks that terrain_bench --samples wrote.

samples.py PROGRAM FILE [--rows 40] [--under NAME] [--lines NAME]
"""
import argparse
import collections
import re
import subprocess


def names(program: str, addresses: list[str]) -> dict[str, list[tuple[str, str]]]:
    """Every function that an address lies in, the innermost inlined one first."""
    # A return address may belong to the next line: look one byte earlier.
    asked = [hex(int(a, 16) - 1) for a in addresses]
    base = 0
    for line in subprocess.run(["nm", program], capture_output=True, text=True, check=True).stdout.splitlines():
        if line.endswith(" __executable_start"):
            base = int(line.split()[0], 16)
    asked = [hex(int(a, 16) + base) for a in asked]
    out = subprocess.run(["addr2line", "-a", "-i", "-f", "-C", "-e", program], input="\n".join(asked),
                         capture_output=True, text=True, check=True).stdout.splitlines()
    found, current, function = {}, None, None
    order = iter(addresses)
    for line in out:
        if re.fullmatch(r"0x[0-9a-f]+", line):
            current = found.setdefault(next(order), [])
            function = None
        elif function is None:
            function = line
        else:
            current.append((function, line.rsplit("/", 1)[-1].split(" ")[0]))
            function = None
    return found


def short(name: str) -> str:
    name = re.sub(r"circuit::(server|gameplay|contracts)::|\(anonymous namespace\)::|std::", "", name)
    while (shorter := re.sub(r"<[^<>]*>", "", name)) != name:
        name = shorter
    return re.sub(r"\(.*", "", name).replace("operator", "operator()") if "operator()" in name else re.sub(r"\(.*", "", name)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("program")
    parser.add_argument("file")
    parser.add_argument("--rows", type=int, default=40)
    parser.add_argument("--under", help="only stacks with a function of this name")
    parser.add_argument("--lines", help="lines of the functions with this name, innermost only")
    options = parser.parse_args()
    stacks = [line.split() for line in open(options.file, encoding="ascii")]
    found = names(options.program, sorted({a for s in stacks for a in s}))
    inner, anywhere, lines = collections.Counter(), collections.Counter(), collections.Counter()
    total = 0
    for stack in stacks:
        frames = [(short(f), at) for a in stack for f, at in found[a]]
        if not frames or options.under and not any(options.under in f for f, _ in frames):
            continue
        total += 1
        # Helpers of the standard library count for the function that uses them.
        own = next((f for f, at in frames if at.split(":")[0].endswith((".cpp", ".hpp"))), frames[0][0])
        inner[own] += 1
        anywhere.update({f for f, _ in frames})
        if options.lines and options.lines in frames[0][0]:
            lines[frames[0][1]] += 1
    print(f"{total} samples")
    for title, counter in (("innermost", inner), ("anywhere", anywhere), ("lines", lines)):
        print(f"-- {title}")
        for name, count in counter.most_common(options.rows):
            print(f"{100 * count / max(total, 1):6.1f} %  {name[:110]}")


if __name__ == "__main__":
    main()
