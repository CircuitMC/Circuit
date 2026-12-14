#!/usr/bin/env python3
"""Report resource use in tick windows after an independent restart check."""
import argparse
import json
from pathlib import Path
import re
import subprocess
import sys

from run import CHECK_FIELDS, engine_flags, parse_fields, sha256, validate_check

WORK = ("commands", "events", "blocks", "block_entities", "entities", "scheduled", "draws")
RESOURCES = ("reads", "writes", "random_columns", "requested_columns", "allocations", "allocated_bytes")
COUNTS = CHECK_FIELDS - set("wl version engine mode trace rules packs input start digest".split())


def resource_fields(engine):
    if engine == "strict":
        return ("section_lookups", *RESOURCES[1:], "storage_columns")
    return RESOURCES


def number(value):
    if not value.isascii() or not value.isdecimal() or len(value) > 20 or int(value) >= 1 << 64:
        raise ValueError(f"invalid count {value!r}")
    return int(value)


def parse_pass(lines, version, path, ticks, fingerprint, collect, engine="oracle"):
    if len(lines) != ticks + 1:
        raise ValueError(f"{path}: incomplete or extra output")
    header = parse_fields(lines[-1], "RESOURCE" if collect else "CHECK", path)
    rss = None
    if collect:
        rss = number(header.pop("peak_rss_kib", ""))
        if not rss:
            raise ValueError(f"{path}: missing process peak RSS")
    validate_check(header, version, path, ticks, fingerprint, engine)
    for key in ("start", "digest"):
        if not re.fullmatch("[0-9a-f]{16}", header[key]):
            raise ValueError(f"{path}: invalid {key}")
    for key in COUNTS:
        header[key] = number(header[key])
    names = WORK + resource_fields(engine) if collect else WORK
    rows = []
    for index, line in enumerate(lines[:-1], 1):
        row = parse_fields(line, "TICK", path)
        if row.pop("index", "") != str(index) or row.keys() != set(names):
            raise ValueError(f"{path}: invalid tick {index}")
        rows.append({key: number(row[key]) for key in names})
    for key in WORK:
        if sum(row[key] for row in rows) != header[key]:
            raise ValueError(f"{path}: {key} total disagrees with ticks")
    return header, rows, rss


def report(binary, collector, version, path, ticks, fingerprint, width, engine="oracle"):
    def invoke(program, mode):
        command = [program, mode, version, path, str(ticks)] + engine_flags(engine)
        lines = subprocess.check_output(command, text=True).splitlines()
        return parse_pass(lines, version, path, ticks, fingerprint, mode == "--collect", engine)

    check, reference, _ = invoke(binary, "--work")
    header, rows, rss = invoke(collector, "--collect")
    if header != check:
        raise ValueError(f"{path}: resource pass disagrees with check")
    for index, (expected, actual) in enumerate(zip(reference, rows, strict=True), 1):
        if not expected.items() <= actual.items():
            raise ValueError(f"{path}: work differs at tick {index}")
    windows = []
    for offset in range(0, ticks, width):
        window = rows[offset:offset + width]
        totals = {key: sum(row[key] for row in window) for key in WORK + resource_fields(engine)}
        windows.append(dict(first=offset + 1, last=offset + len(window), **totals))
    return dict(header, peak_rss_kib=rss, windows=windows)


def run(binary, collector, version, paths, ticks, width, engine="oracle"):
    if not 1 <= ticks <= 10_000 or not 1 <= width <= 10_000:
        raise ValueError("ticks and slice width must be in 1..10000")
    if len({path.stem for path in paths}) != len(paths):
        raise ValueError("duplicate workload name")
    hashes = {p: sha256(p) for p in [binary, collector, *paths]}
    results = []
    for path in paths:
        result = report(binary, collector, version, path, ticks, hashes[path], width, engine)
        results.append(dict(result, check_build=hashes[binary], resource_build=hashes[collector]))
    for path, before in hashes.items():
        if sha256(path) != before:
            raise ValueError(f"{path}: changed during the run")
    return results


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", choices=("oracle", "strict"), default="oracle")
    parser.add_argument("binary", type=Path)
    parser.add_argument("collector", type=Path)
    parser.add_argument("version", choices=("java-1.21.4", "java-1.21.8"))
    parser.add_argument("paths", type=Path, nargs="+")
    parser.add_argument("--ticks", type=int, required=True)
    parser.add_argument("--slice", dest="width", type=int, required=True)
    try:
        for row in run(**vars(parser.parse_args())):
            print(json.dumps(row, sort_keys=True))
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(f"resources.py: {error}")
