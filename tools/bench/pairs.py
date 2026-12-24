#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Compare two copies of server_bench on a machine that has other work.

    pairs.py [--cpu N] [--groups N] [--out FILE] [--ticks N] [--warmup N] A B VERSION INPUT...

Each group runs A B B A. A third series runs A against itself in the same
way: the spread of its ratios is what the machine does on its own. A ratio is
the thread CPU time of B over that of A for two neighbouring runs. Runs must
agree on the final state and on every frame count. Copy the programs first,
because any build in the tree replaces them.
"""
import argparse
import hashlib
import os
import statistics
import subprocess
import sys
from pathlib import Path

MEASURES = ("cpu_mean", "cpu_p50", "cpu_p99")
SAME = ("digest", "frames", "frame_bytes", "loaded", "entities", "ticks")


def fields(line):
    found = dict(word.split("=", 1) for word in line.split()[1:])
    if "cpu_ns" in found:
        found["cpu_mean"] = statistics.fmean(map(int, found["cpu_ns"].split(","))) / 1e6
    return found


def run(binary, arguments, out, label):
    load = os.getloadavg()[0]
    result = subprocess.run([binary, "--time", *arguments], capture_output=True, text=True)
    if result.returncode:
        raise RuntimeError(f"{label}: exit {result.returncode}: {result.stderr.strip()}")
    line = result.stdout.strip().splitlines()[-1]
    if out:
        print(f"{label} load={load:.1f} {line}", file=out, flush=True)
    return fields(line)


def ratios(a, b, arguments, groups, out, label, seen):
    found, first, second = ({name: [] for name in MEASURES} for _ in range(3))
    for group in range(groups):
        runs = [run(binary, arguments, out, f"{label}.{group}.{i}") for i, binary in enumerate((a, b, b, a))]
        for r in runs:
            state = tuple(r[name] for name in SAME)
            if seen.setdefault("state", state) != state:
                raise RuntimeError(f"{label}: different work: {state} and {seen['state']}")
        for left, right in ((runs[0], runs[1]), (runs[3], runs[2])):
            for name in found:
                found[name].append(float(right[name]) / float(left[name]))
                first[name].append(float(left[name]))
                second[name].append(float(right[name]))
    return found, first, second


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cpu", type=int)
    parser.add_argument("--groups", type=int, default=3)
    parser.add_argument("--ticks")
    parser.add_argument("--warmup")
    parser.add_argument("--out", type=Path)
    parser.add_argument("a")
    parser.add_argument("b")
    parser.add_argument("version")
    parser.add_argument("inputs", nargs="+")
    options = parser.parse_args()
    if options.cpu is not None:
        os.sched_setaffinity(0, {options.cpu})
    for binary in (options.a, options.b):
        print(f"{binary} sha256={hashlib.sha256(Path(binary).read_bytes()).hexdigest()}")
    out = options.out.open("a") if options.out else None
    for name in options.inputs:
        arguments = [name, options.version]
        for option in ("ticks", "warmup"):
            if getattr(options, option):
                arguments += ["--" + option, getattr(options, option)]
        seen = {}
        load = os.getloadavg()[0]
        control, _, _ = ratios(options.a, options.a, arguments, options.groups, out, f"{name}.AA", seen)
        change, a, b = ratios(options.a, options.b, arguments, options.groups, out, f"{name}.AB", seen)
        for what in MEASURES:
            low, high = min(control[what]), max(control[what])
            middle = statistics.median(change[what])
            verdict = "faster" if max(change[what]) < low else "slower" if min(change[what]) > high else "not shown"
            print(f"{name} {options.version} {what}: A={statistics.median(a[what]):.3f} ms B={statistics.median(b[what]):.3f} ms"
                  f" B/A={middle:.3f} [{min(change[what]):.3f}, {max(change[what]):.3f}]"
                  f" A/A=[{low:.3f}, {high:.3f}] {verdict} load={load:.1f}..{os.getloadavg()[0]:.1f}", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
