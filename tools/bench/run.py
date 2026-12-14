#!/usr/bin/env python3
"""Run the reference benchmark serially. Publish the rows only after all checks pass."""
import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import sys

from table import check_samples

# Reject incomplete results even if both passes omitted the same field.
CHECK_FIELDS = set("""wl version engine mode workers trace seed rules packs input settle ticks peak start loaded tickets
                      presences initial_blocks random random_tick commands events blocks block_entities entities scheduled
                      draws end_random end_random_tick digest""".split())


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def parse_fields(line, prefix, path):
    if not line.startswith(prefix + " "):
        raise ValueError(f"{path}: expected {prefix}")
    fields = {}
    for token in line[len(prefix):].split():
        key, _, value = token.partition("=")
        if not key or not value or "=" in value or key in fields:
            raise ValueError(f"{path}: malformed result")
        fields[key] = value
    return fields


def engine_flags(engine):
    if engine not in ("oracle", "strict"):
        raise ValueError("unknown engine")
    return ["--strict"] if engine == "strict" else []


def validate_check(fields, version, path, ticks, fingerprint, engine="oracle"):
    required = dict(wl=path.name, version=version, mode="release", engine=engine, workers="1",
                    input=fingerprint, ticks=str(ticks), trace="full", packs="none", seed="0")
    if engine not in ("oracle", "strict") or not required.items() <= fields.items() or fields.keys() != CHECK_FIELDS:
        raise ValueError(f"{path}: wrong check result")


def invoke(binary, version, path, ticks, fingerprint, reference=None, engine="oracle"):
    timed = reference is not None
    command = [binary, "--time" if timed else "--check", version, path, str(ticks)] + engine_flags(engine)
    lines = subprocess.check_output(command, text=True).splitlines()
    if len(lines) != 1:
        raise ValueError(f"{path}: missing or duplicate result")
    fields = parse_fields(lines[0], "RUN" if timed else "CHECK", path)
    if timed:
        check_samples(path.name, fields)
        for key in ("mean", "p50", "p95", "p99", "max", "samples_ns"):
            if fields.pop(key, None) is None:
                raise ValueError(f"{path}: missing metric {key}")
        if fields != reference:
            raise ValueError(f"{path}: timed run disagrees with check")
        return lines[0]
    validate_check(fields, version, path, ticks, fingerprint, engine)
    return fields


def run(binary, version, paths, ticks, repetitions, cpu, order="fixed", engine="oracle"):
    if order not in ("fixed", "alternating"):
        raise ValueError("unknown workload order")
    if ticks <= 0 or repetitions <= 0:
        raise ValueError("ticks and repetitions must be positive")
    if len({path.stem for path in paths}) != len(paths):
        raise ValueError("duplicate workload name")
    if cpu not in os.sched_getaffinity(0):
        raise ValueError("CPU outside the allowed set")
    os.sched_setaffinity(0, {cpu})
    build = sha256(binary)
    inputs = {p: sha256(p) for p in paths}
    checks = {p: invoke(binary, version, p, ticks, inputs[p], engine=engine) for p in paths}
    rows = []
    for repetition in range(1, repetitions + 1):
        reverse = order == "alternating" and repetition % 2 == 0
        for path in reversed(paths) if reverse else paths:
            row = invoke(binary, version, path, ticks, inputs[path], checks[path], engine)
            rows.append(f"{row} build={build} cpu={cpu} repeat={repetition} repeats={repetitions} order={order}")
    if sha256(binary) != build:
        raise ValueError("benchmark binary changed during the run")
    if any(sha256(p) != digest for p, digest in inputs.items()):
        raise ValueError("workload changed during the run")
    return rows


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", choices=("oracle", "strict"), default="oracle")
    parser.add_argument("binary", type=Path)
    parser.add_argument("version", choices=("java-1.21.4", "java-1.21.8"))
    parser.add_argument("paths", type=Path, nargs="+")
    parser.add_argument("--ticks", type=int, required=True)
    parser.add_argument("--repetitions", type=int, required=True)
    parser.add_argument("--cpu", type=int, required=True)
    parser.add_argument("--order", choices=("fixed", "alternating"), default="fixed")
    args = parser.parse_args()
    try:
        for row in run(**vars(args)):
            print(row)
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as error:
        sys.exit(f"run.py: {error}")
