#!/usr/bin/env python3
"""Turns engine_bench output into Markdown tables.

usage: table.py <runs.txt> [scaling|summary|digests|phases]

  scaling  one row per workload and worker count: mean, p50, p95, p99
  summary  one row per workload: the mean at every worker count
  digests  one row per workload: size, regions and the world digest
  phases   one row per workload: microseconds per tick by phase

Each cell is the median over the repetitions of one workload and worker count.
`spread` is (max - min) / median of the repetitions' mean tick time. The
script exits with status 1 when a workload's digest differs between runs: the
worker count must never change the result.
"""
import collections
import math
import statistics
import sys

PHASES = ["ph_commands", "ph_block_ticks", "ph_fluid_ticks", "ph_chunks", "ph_random_ticks", "ph_block_events", "ph_entities",
          "ph_block_entities", "light", "layout_rest"]
PHASE_TITLES = ["commands", "block ticks", "fluid ticks", "chunk stage", "random ticks", "block events", "entities", "block entities",
                "light (within the phases)", "between the phases"]


# The legacy driver has no version or engine fields. If a run supplies
# them, every repetition of that workload must supply the same values.
CONDITIONS = ("wl", "ticks", "loaded", "version", "engine", "mode", "trace", "seed", "rules", "packs", "input", "task_times",
              "settle", "peak", "start", "tickets", "presences", "initial_blocks", "random", "random_tick", "commands",
              "events", "blocks", "block_entities", "entities", "scheduled", "draws", "end_random", "end_random_tick",
              "build", "cpu", "repeats", "order")


def check_samples(name, row):
    try:
        samples = sorted(int(n) for n in row["samples_ns"].split(","))
        if len(samples) != int(row["ticks"]) or samples[0] < 0:
            raise ValueError
        expected = {"mean": statistics.mean(samples) / 1e6}
        for p in (50, 95, 99):
            expected[f"p{p}"] = samples[(p * len(samples) + 99) // 100 - 1] / 1e6
        if "max" in row:
            expected["max"] = samples[-1] / 1e6
        if any(not math.isclose(float(row[key]), value, abs_tol=1e-9) for key, value in expected.items()):
            raise ValueError
    except (ValueError, KeyError, OverflowError):
        raise ValueError(f"{name}: inconsistent samples_ns or summary") from None


def read(path, *, diagnostic):
    runs, first = collections.defaultdict(list), {}
    with open(path) as f:
        for number, line in enumerate(f, 1):
            words = line.split()
            if not words or words[0] != "RUN":
                continue
            fields = {}
            for token in words[1:]:
                key, _, value = token.partition("=")
                if not key or not value or key in fields:
                    raise ValueError(f"line {number}: invalid or duplicate {key!r}")
                fields[key] = value
            for key in ("wl", "workers", "ticks", "digest"):
                if key not in fields:
                    raise ValueError(f"line {number}: missing {key}")
            for key in ("workers", "ticks"):
                if not fields[key].isascii() or not fields[key].isdigit() or int(fields[key]) <= 0:
                    raise ValueError(f"line {number}: expected positive {key}")
            name = fields["wl"].rsplit(".", 1)[0]
            reference = first.setdefault(name, fields)
            for key in CONDITIONS:
                if reference.get(key) != fields.get(key):
                    raise ValueError(f"line {number}: {name} has inconsistent {key}")
            if not diagnostic and reference["digest"] != fields["digest"]:
                raise ValueError(f"line {number}: {name} has conflicting digests (use the digests report for details)")
            runs[(name, int(fields["workers"]))].append(fields)
    if not first:
        raise ValueError("no RUN records")
    return runs, list(first)


def check_metrics(runs, mode):
    # Check the entire input before emitting even the first workload.
    required = {
        "summary": ["mean", "p50", "p95", "p99"],
        "scaling": ["mean", "p50", "p95", "p99"],
        "digests": ["attempts", "tasks", "loaded", "regions"],
        "phases": ["mean", "runner", "commit", *PHASES],
    }
    for (name, _), rows in runs.items():
        if any("repeat" in row or "repeats" in row for row in rows):
            if any(row.get("repeats") != str(len(rows)) for row in rows) or (
                    {row.get("repeat") for row in rows} != {str(i + 1) for i in range(len(rows))}):
                raise ValueError(f"{name}: missing or duplicate repetition")
        metrics = required[mode]
        if mode == "digests" and rows[0].get("engine") in ("oracle", "strict"):
            metrics = ["loaded"]
        if mode == "phases" and all(row.get("task_times") == "1" for row in rows):
            metrics = metrics + ["work", "critical"]
        for row in rows:
            if "samples_ns" in row or "repeats" in row:
                check_samples(name, row)
            for field in metrics:
                try:
                    value = float(row[field])
                except (KeyError, ValueError):
                    raise ValueError(f"{name}: missing or invalid {field}") from None
                if not math.isfinite(value) or (field == "mean" and value <= 0):
                    raise ValueError(f"{name}: invalid {field}")


def median(rows, field, per_tick=False):
    return statistics.median(float(r[field]) / (float(r["ticks"]) if per_tick else 1.0) for r in rows)


def main():
    mode = sys.argv[2] if len(sys.argv) > 2 else "scaling"
    if len(sys.argv) not in (2, 3) or mode not in ("summary", "scaling", "phases", "digests"):
        sys.exit(__doc__)
    try:
        runs, order = read(sys.argv[1], diagnostic=mode == "digests")
        check_metrics(runs, mode)
    except (OSError, ValueError) as error:
        sys.exit(f"table.py: {error}")
    workers = sorted({w for _, w in runs})
    status = 0
    if mode == "scaling":
        print("| Workload | Workers | mean ms | p50 | p95 | p99 | against 1 worker | spread | runs |")
        print("| --- | --- | --- | --- | --- | --- | --- | --- | --- |")
        for name in order:
            base = None
            for w in workers:
                rows = runs.get((name, w))
                if not rows:
                    continue
                mean = median(rows, "mean")
                base = base if base is not None else mean
                means = [float(r["mean"]) for r in rows]
                spread = (max(means) - min(means)) / mean * 100
                print(f"| {name} | {w} | {mean:.3f} | {median(rows, 'p50'):.3f} | {median(rows, 'p95'):.3f} | {median(rows, 'p99'):.3f} | "
                      f"{base / mean:.2f}x | {spread:.0f} % | {len(rows)} |")
    elif mode == "summary":
        first = workers[0]
        print(f"| Workload | {first} worker{'s' if first > 1 else ''}: mean / p50 / p95 / p99 ms | "
              + " | ".join(f"{w} workers: mean" for w in workers[1:]) + " | largest spread |")
        print("| --- | --- | " + " | ".join("---" for _ in workers[1:]) + " | --- |")
        for name in order:
            rows = runs.get((name, first))
            if not rows:
                continue
            base = median(rows, "mean")
            cells, spreads = [], []
            for w in workers:
                cell = runs.get((name, w))
                if not cell:
                    cells.append("-")
                    continue
                mean = median(cell, "mean")
                means = [float(r["mean"]) for r in cell]
                spreads.append((max(means) - min(means)) / mean * 100)
                cells.append(f"{mean:.3f} ({base / mean:.2f}x)")
            print(f"| {name} | {base:.3f} / {median(rows, 'p50'):.3f} / {median(rows, 'p95'):.3f} / {median(rows, 'p99'):.3f} | "
                  + " | ".join(cells[1:]) + f" | {max(spreads):.0f} % |")
    elif mode == "digests":
        print("| Workload | Timed ticks | Loaded columns | Regions | Tasks per attempt | Digest | Same in every run |")
        print("| --- | --- | --- | --- | --- | --- | --- |")
        for name in order:
            rows = [r for w in workers for r in runs.get((name, w), [])]
            digests = sorted({r["digest"] for r in rows})
            same = len(digests) == 1
            status |= 0 if same else 1
            scheduler = "— | —"
            if rows[0].get("engine") not in ("oracle", "strict"):
                attempts = median(rows, "attempts")
                tasks = median(rows, "tasks") / attempts if attempts else 0.0
                scheduler = f"{median(rows, 'regions'):.0f} | {tasks:.1f}"
            print(f"| {name} | {rows[0]['ticks']} | {rows[0]['loaded']} | {scheduler} | "
                  f"`{' '.join(digests)}` | {'yes' if same else 'NO'} |")
    elif mode == "phases":
        # Microseconds per tick, at the smallest worker count that was run.
        print("| Workload | Workers | tick µs | " + " | ".join(PHASE_TITLES) + " | rule work | critical path | in the job runner | commit |")
        print("| --- | --- | --- | " + " | ".join("---" for _ in PHASE_TITLES) + " | --- | --- | --- | --- |")
        for name in order:
            for w in workers:
                rows = runs.get((name, w))
                if not rows or w != min(v for n, v in runs if n == name):
                    continue
                us = lambda field: f"{median(rows, field, per_tick=True) * 1000:.0f}"
                timed = all(r.get("task_times") == "1" for r in rows)
                print(f"| {name} | {w} | {median(rows, 'mean') * 1000:.0f} | " + " | ".join(us(p) for p in PHASES)
                      + f" | {us('work') if timed else '-'} | {us('critical') if timed else '-'} | {us('runner')} | {us('commit')} |")
    sys.exit(status)


if __name__ == "__main__":
    main()
