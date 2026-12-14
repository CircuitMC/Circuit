#!/usr/bin/env python3
"""Verify a complete reference series and report its spread and time windows."""
import argparse
import json
from pathlib import Path
import re
from statistics import median
import sys

from resources import COUNTS, WORK, number, resource_fields
from run import CHECK_FIELDS, parse_fields, sha256, validate_check
from table import check_samples

TICKS = 256
WIDTH = 32
REPEATS = 6
METRICS = ("mean", "p50", "p95", "p99", "max")


def unique_fields(items):
    fields = dict(items)
    if len(fields) != len(items):
        raise ValueError("duplicate resource field")
    return fields


def count(value):
    return type(value) is int and 0 <= value < 1 << 64


def reference(line, path, version, fingerprint, build, resource_build, engine="oracle"):
    data = json.loads(line, object_pairs_hook=unique_fields)
    if not isinstance(data, dict) or data.keys() != CHECK_FIELDS | {"check_build", "resource_build", "peak_rss_kib", "windows"}:
        raise ValueError(f"{path}: incomplete or unexpected resource fields")
    if data["check_build"] != build or data["resource_build"] != resource_build:
        raise ValueError(f"{path}: different executables")
    if not count(data["peak_rss_kib"]) or not data["peak_rss_kib"]:
        raise ValueError(f"{path}: invalid RSS")
    if not all(count(data[k]) for k in COUNTS) or not all(isinstance(data[k], str) for k in CHECK_FIELDS - COUNTS):
        raise ValueError(f"{path}: invalid resource header")
    header = {k: str(data[k]) for k in CHECK_FIELDS}
    validate_check(header, version, path, TICKS, fingerprint, engine)
    if not all(re.fullmatch("[0-9a-f]{16}", data[k]) for k in ("start", "digest")):
        raise ValueError(f"{path}: invalid digest")
    windows = data["windows"]
    if not isinstance(windows, list) or len(windows) != TICKS // WIDTH:
        raise ValueError(f"{path}: missing or extra windows")
    keys = set(WORK + resource_fields(engine)) | {"first", "last"}
    for offset, window in zip(range(0, TICKS, WIDTH), windows, strict=True):
        if (not isinstance(window, dict) or window.keys() != keys or not all(map(count, window.values()))
                or window["first"] != offset + 1 or window["last"] != offset + WIDTH):
            raise ValueError(f"{path}: invalid window at tick {offset + 1}")
    for key in WORK:
        if sum(window[key] for window in windows) != data[key]:
            raise ValueError(f"{path}: {key} total disagrees with windows")
    return header, data


def summarize(data, runs):
    samples = [r["samples_ns"] for r in runs]
    # Equal-length runs allow the threshold to use raw totals. Keep the
    # middle pair as integers so rounding never changes a borderline result.
    totals = sorted(map(sum, samples))
    middle = totals[REPEATS // 2 - 1] + totals[REPEATS // 2]
    span = totals[-1] - totals[0]
    for window in data["windows"]:
        first, last = window["first"] - 1, window["last"]
        window["median_mean_ms"] = median(sum(s[first:last]) for s in samples) / WIDTH / 1e6
    values = {k: median(float(r[k]) for r in runs) for k in METRICS}
    return dict(data, repeats=REPEATS, cpu=int(runs[0]["cpu"]), order="alternating",
                median_ms=values, spread_percent=200 * span / middle, stable=20 * span <= middle)


def report(binary, collector, version, paths, cpu, runs, resources, engine="oracle"):
    if not paths or len({p.stem for p in paths}) != len(paths):
        raise ValueError("missing or duplicate workload name")
    if cpu < 0:
        raise ValueError("invalid CPU")
    build, resource_build = sha256(binary), sha256(collector)
    source = resources.read_text().splitlines()
    lines = runs.read_text().splitlines()
    if len(source) != len(paths) or len(lines) != REPEATS * len(paths):
        raise ValueError("incomplete or extra rows for the requested workload list")
    checks = {p: reference(line, p, version, sha256(p), build, resource_build, engine)
              for p, line in zip(paths, source, strict=True)}
    grouped = {p: [] for p in paths}
    for index, line in enumerate(lines):
        round_index, position = divmod(index, len(paths))
        path = paths[position if round_index % 2 == 0 else -1 - position]
        fields = parse_fields(line, "RUN", path)
        expected = dict(checks[path][0], build=build, cpu=str(cpu), order="alternating",
                        repeat=str(round_index + 1), repeats=str(REPEATS))
        if fields.keys() != expected.keys() | set(METRICS) | {"samples_ns"} or not expected.items() <= fields.items():
            raise ValueError(f"{path}: row {index + 1} disagrees with schedule or resource run")
        check_samples(path.name, fields)
        fields["samples_ns"] = [number(s) for s in fields["samples_ns"].split(",")]
        if float(fields["mean"]) <= 0 or not any(fields["samples_ns"]):
            raise ValueError(f"{path}: nonpositive mean")
        grouped[path].append(fields)
    return [summarize(checks[p][1], grouped[p]) for p in paths]


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", choices=("oracle", "strict"), default="oracle")
    parser.add_argument("binary", type=Path)
    parser.add_argument("collector", type=Path)
    parser.add_argument("version", choices=("java-1.21.4", "java-1.21.8"))
    parser.add_argument("paths", type=Path, nargs="+")
    parser.add_argument("--cpu", type=int, required=True)
    parser.add_argument("--runs", type=Path, required=True)
    parser.add_argument("--resources", type=Path, required=True)
    try:
        for result in report(**vars(parser.parse_args())):
            print(json.dumps(result, sort_keys=True))
    except (OSError, ValueError) as error:
        sys.exit(f"baseline.py: {error}")
