#!/usr/bin/env python3
"""Exercise the benchmark reports through their command line."""
import json
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
from pathlib import Path

TABLE = Path(__file__).resolve().parents[2] / "tools/bench/table.py"
TIMINGS = ("summary", "scaling", "phases")
RUN = ("RUN wl=sample.wl workers=1 ticks=600 digest=aaa loaded=16 regions=1 attempts=1 tasks=1 "
       "mean=1 p50=1 p95=1 p99=1 ph_commands=1 ph_block_ticks=1 ph_fluid_ticks=1 ph_chunks=1 "
       "ph_random_ticks=1 ph_block_events=1 ph_entities=1 ph_block_entities=1 light=1 "
       "layout_rest=1 runner=1 commit=1")


def report(mode, *rows):
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "runs.txt"
        path.write_text("driver diagnostic\n" + "\n".join(rows) + "\n")
        return subprocess.run([sys.executable, TABLE, path, mode], text=True, capture_output=True)


class BenchTableTest(unittest.TestCase):
    def rejected(self, mode, *rows, reason):
        result = report(mode, *rows)
        self.assertEqual(result.returncode, 1)
        self.assertEqual(result.stdout, "")
        self.assertNotIn("Traceback", result.stderr)
        self.assertIn(reason, result.stderr)

    def test_legacy_repetitions_and_separate_workloads(self):
        for mode in (*TIMINGS, "digests"):
            result = report(mode, RUN, RUN.replace("mean=1", "mean=3"), RUN.replace("workers=1", "workers=2"),
                            RUN.replace("sample", "other").replace("aaa", "bbb"))
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("| sample |", result.stdout)
            self.assertIn("| other |", result.stdout)
            if mode == "summary":
                self.assertIn("| sample | 2.000 /", result.stdout)

    def test_digest_mismatch_stops_every_timing_report_before_output(self):
        for workers in (1, 2):
            row = RUN.replace("aaa", "bbb").replace("workers=1", f"workers={workers}")
            for mode in TIMINGS:
                with self.subTest(mode=mode, workers=workers):
                    self.rejected(mode, RUN.replace("sample", "first"), RUN, row, reason="digest")
            diagnostic = report("digests", RUN, row)
            self.assertEqual(diagnostic.returncode, 1)
            self.assertIn("aaa bbb", diagnostic.stdout)
            self.assertIn("NO", diagnostic.stdout)

    def test_whitespace_cannot_hide_a_run(self):
        for prefix in ("  RUN ", "RUN\t"):
            row = RUN.replace("RUN ", prefix).replace("aaa", "bbb")
            self.rejected("summary", RUN, row, reason="digest")
        self.rejected("summary", RUN, "RUN", reason="wl")

    def test_incomplete_metrics_do_not_leave_partial_tables(self):
        for mode, key in [("summary", "mean"), ("scaling", "p95"), ("phases", "ph_commands"), ("digests", "attempts")]:
            for value in ("nan", "bad"):
                row = RUN.replace("sample", "second").replace(f"{key}=1", f"{key}={value}")
                self.rejected(mode, RUN, row, reason=key)
        self.rejected("summary", RUN.replace("mean=1", "mean=0"), reason="mean")

    def test_missing_or_ambiguous_results(self):
        self.rejected("summary", reason="no RUN")
        for row in (RUN.replace("digest=aaa", ""), RUN + " digest=bbb", RUN.replace("digest=aaa", "digest=")):
            self.rejected("scaling", row, reason="digest")

    def test_mixed_inputs_do_not_become_repetitions(self):
        for key in ("version", "engine", "mode", "trace", "seed", "rules", "packs", "input", "task_times", "order"):
            for suffix in ("", f" {key}=1"):
                with self.subTest(key=key, suffix=suffix):
                    self.rejected("summary", RUN + f" {key}=0", RUN + suffix, reason=key)
        for old, new in (("ticks=600", "ticks=10"), ("loaded=16", "loaded=8"), ("wl=sample.wl", "wl=sample.ctrace")):
            self.rejected("summary", RUN, RUN.replace(old, new), reason=old.split("=")[0])

    def test_reference_work_and_samples(self):
        # The sequential reference adapter has no region or task scheduler.
        row = ("RUN wl=observer.wl workers=1 ticks=2 digest=abc loaded=25 engine=oracle mean=1.5 p50=1 p95=2 p99=2 "
               "samples_ns=1000000,2000000 settle=60 start=def block_entities=7")
        for mode in ("summary", "scaling", "digests"):
            result = report(mode, row)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("| observer |", result.stdout)
        for key, value in (("block_entities=7", "block_entities=8"), ("start=def", "start=fff"), ("settle=60", "settle=40")):
            self.rejected("summary", row, row.replace(key, value), reason=key.split("=")[0])
        first = row + " repeats=2 repeat=1"
        self.rejected("summary", first, reason="repetition")
        self.rejected("summary", first, first, reason="repetition")
        self.assertEqual(report("summary", first, row + " repeats=2 repeat=2").returncode, 0)
        self.rejected("summary", row + " max=5", reason="samples_ns")
        for bad in ("1", "1,2,3", "-1,2", "1,nan", "1000000,1500000"):
            self.rejected("summary", row.replace("1000000,2000000", bad), reason="samples_ns")

    def test_reference_runner_checks_inventory_and_work(self):
        sys.path.insert(0, str(TABLE.parent))
        try:
            import run as benchmark
        finally:
            sys.path.pop(0)
        binary, path = Path("engine_bench"), Path("sample.wl")
        check = ("wl=sample.wl version=java-1.21.8 engine=oracle mode=release workers=1 trace=full seed=0 rules=ref "
                 "packs=none input=abc settle=2 ticks=2 peak=4 start=def loaded=25 tickets=1 presences=0 initial_blocks=0 "
                 "random=123 random_tick=45 commands=0 events=3 blocks=0 block_entities=0 entities=0 scheduled=0 draws=0 "
                 "end_random=123 end_random_tick=45 digest=789")
        row = f"RUN {check} mean=1.5 p50=1 p95=2 p99=2 max=2 samples_ns=1000000,2000000"

        def invoke(lines, reference=None):
            with patch.object(benchmark.subprocess, "check_output", return_value=lines):
                return benchmark.invoke(binary, "java-1.21.8", path, 2, "abc", reference)

        baseline = invoke("CHECK " + check)
        self.assertEqual(invoke(row, baseline), row)
        for bad in ("", "CHECK " + check.replace("draws=0 ", ""), "CHECK " + check.replace("input=abc", "input=fff")):
            with self.assertRaises(ValueError):
                invoke(bad)
        for bad in (row + "\n" + row, row.replace("events=3", "events=4"), row.replace("digest=789", "digest=012")):
            with self.assertRaises(ValueError):
                invoke(bad, baseline)
        with self.assertRaisesRegex(ValueError, "duplicate workload"):
            benchmark.run(binary, "java-1.21.8", [path, path], 2, 1, 0)

    def test_resource_windows_and_failed_checks(self):
        sys.path.insert(0, str(TABLE.parent))
        try:
            import resources
        finally:
            sys.path.pop(0)
        path = Path("sample.wl")
        header = ("wl=sample.wl version=java-1.21.8 engine=oracle mode=release workers=1 trace=full seed=0 rules=ref "
                  "packs=none input=abc settle=2 ticks=3 peak=4 start=000000000000000f loaded=25 tickets=1 presences=0 "
                  "initial_blocks=0 random=123 random_tick=45 commands=0 events=3 blocks=0 block_entities=0 entities=0 "
                  "scheduled=0 draws=10 end_random=30 end_random_tick=45 digest=00000000000000af")
        ticks = [f"TICK index={i} commands=0 events=1 blocks=0 block_entities=0 entities=0 scheduled=0 draws={draws}"
                 for i, draws in enumerate((3, 4, 3), 1)]
        extra = " reads=3 writes=0 random_columns=1 requested_columns=2 allocations=5 allocated_bytes=200"
        check = "\n".join([*ticks, "CHECK " + header])
        measured = "\n".join([*(line + extra for line in ticks), f"RESOURCE {header} peak_rss_kib=2048"])

        def invoke(reference, result, engine="oracle"):
            with patch.object(resources.subprocess, "check_output", side_effect=[reference, result]):
                return resources.report("bench", "collector", "java-1.21.8", path, 3, "abc", 2, engine)

        strict = check.replace("engine=oracle", "engine=strict")
        collector = measured.replace("engine=oracle", "engine=strict").replace("reads=", "storage_columns=4 section_lookups=")
        report = invoke(strict, collector, "strict")
        self.assertEqual(report["windows"][0]["storage_columns"], 8)
        self.assertEqual(report["windows"][0]["section_lookups"], 6)
        for reference, data in [(check, measured), (strict, measured), (check, collector),
                                (strict, collector.replace("storage_columns=4 ", ""))]:
            with self.assertRaises(ValueError):
                invoke(reference, data, "strict")
        with self.assertRaises(ValueError):
            invoke(strict, collector)
        result = invoke(check, measured)
        self.assertEqual(result["peak_rss_kib"], 2048)
        self.assertEqual([(w["first"], w["last"], w["draws"], w["requested_columns"], w["allocated_bytes"])
                          for w in result["windows"]], [(1, 2, 7, 4, 400), (3, 3, 3, 2, 200)])
        for bad in (measured.replace("peak_rss_kib=2048", ""), measured.replace("kib=2048", "kib=0"),
                    measured.replace("reads=3", "reads=-3"), measured.replace("writes=0", "writes=0 writes=0"),
                    measured.replace("allocated_bytes=200", ""), measured.replace("index=2", "index=3"),
                    measured.replace("draws=10", "draws=9"), measured.replace("af", "bf"),
                    measured.replace("rules=ref", "rules=changed"), measured + " mean=1", measured + "\n" + measured):
            with self.assertRaises(ValueError):
                invoke(check, bad)
        # A different distribution of rejections has the same total and digest.
        swapped = measured.replace("draws=4 ", "draws=3 ").replace("draws=3 ", "draws=4 ", 1)
        with self.assertRaisesRegex(ValueError, "work differs at tick 1"):
            invoke(check, swapped)
        for missing in ("scheduled=0 ", "events=1 ", "random_tick=45 "):
            with self.assertRaises(ValueError):
                invoke(check.replace(missing, ""), measured.replace(missing, ""))
        with self.assertRaisesRegex(ValueError, "wrong check"):
            invoke(check.replace("workers=1", "workers=2"), measured.replace("workers=1", "workers=2"))
        with self.assertRaisesRegex(ValueError, "duplicate workload"):
            resources.run("bench", "collector", "java-1.21.8", [path, path], 3, 2)
        with self.assertRaisesRegex(ValueError, "changed during"):
            with patch.object(resources, "sha256", side_effect=["a", "b", "abc", "a", "c"]), \
                    patch.object(resources.subprocess, "check_output", side_effect=[check, measured]):
                resources.run("bench", "collector", "java-1.21.8", [path], 3, 2)

    def test_alternating_runner_uses_the_complete_input_list(self):
        sys.path.insert(0, str(TABLE.parent))
        try:
            import run as bench
        finally:
            sys.path.pop(0)
        with tempfile.TemporaryDirectory() as tmp:
            paths = [Path(tmp) / f"{name}.wl" for name in "abc"]
            for path in paths:
                path.write_text(path.name)

            def run(order):
                with patch.object(bench.os, "sched_setaffinity"), patch.object(bench, "invoke", return_value="RUN") as invoke:
                    rows = bench.run(TABLE, "java-1.21.8", paths, 256, 3, min(bench.os.sched_getaffinity(0)), order)
                self.assertEqual(len(rows), 9)
                self.assertTrue(all(f"order={order}" in row for row in rows))
                return "".join(call.args[2].stem for call in invoke.call_args_list)

            # One independent check of each input precedes all timing.
            self.assertEqual(run("fixed"), "abcabcabcabc")
            self.assertEqual(run("alternating"), "abcabccbaabc")

    def test_baseline_verifies_inventory_order_and_unrounded_spread(self):
        sys.path.insert(0, str(TABLE.parent))
        try:
            import baseline
        finally:
            sys.path.pop(0)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            inputs = [root / "a.wl", root / "b.ctrace"]
            resources, runs = root / "resources", root / "timings"
            for path in inputs:
                path.write_text(path.name)
            runner = TABLE.with_name("run.py")
            headers, references = [], []
            for path in inputs:
                header = dict(wl=path.name, version="java-1.21.8", engine="oracle", mode="release", workers=1,
                              trace="full", seed=0, rules="ref", packs="none", input=baseline.sha256(path),
                              settle=2, ticks=256, peak=1, start="a"*16, loaded=25, tickets=1, presences=0,
                              initial_blocks=0, random=123, random_tick=4, end_random=456, end_random_tick=5,
                              digest="b"*16, commands=0, events=8, blocks=0, block_entities=0, entities=0,
                              scheduled=0, draws=256)
                headers.append(" ".join(f"{k}={v}" for k, v in header.items()))
                counts = dict.fromkeys(baseline.WORK + baseline.resource_fields("oracle"), 0)
                counts.update(events=1, draws=32)
                windows = [dict(first=i + 1, last=i + 32, **counts) for i in range(0, 256, 32)]
                references.append(json.dumps(dict(header, check_build=baseline.sha256(TABLE),
                                                   resource_build=baseline.sha256(runner),
                                                   windows=windows, peak_rss_kib=1024)))
            rows = []
            for r in range(1, 7):
                for i in ((0, 1) if r % 2 else (1, 0)):
                    ns = 1_100_000 + i if r == 6 else 1_000_000
                    ms = ns / 1e6
                    samples = ",".join([str(ns)] * 256)
                    rows.append(f"RUN {headers[i]} mean={ms} p50={ms} p95={ms} p99={ms} max={ms} samples_ns={samples} "
                                f"build={baseline.sha256(TABLE)} cpu=8 repeat={r} repeats=6 order=alternating")

            def report(timing, reference):
                runs.write_text("\n".join(timing))
                resources.write_text("\n".join(reference))
                return baseline.report(TABLE, runner, "java-1.21.8", inputs, 8, runs, resources)

            a, b = report(rows, references)
            self.assertTrue(a["stable"])
            self.assertEqual(a["spread_percent"], 10)
            self.assertFalse(b["stable"])
            self.assertEqual(a["windows"][-1]["median_mean_ms"], 1)
            for invalid in (rows[:-1], rows + [rows[0]], [rows[1], rows[0], *rows[2:]],
                            [row for row in rows if "a.wl" in row]):
                with self.assertRaises(ValueError):
                    report(invalid, references)
            for old, new in (("repeat=6", "repeat=5"), ("cpu=8", "cpu=0"), ("draws=256", "draws=255"),
                             ("order=alternating", "order=fixed"), ("samples_ns=", "samples_ns=1,")):
                with self.assertRaises(ValueError):
                    report([*rows[:-1], rows[-1].replace(old, new)], references)
            for old, new in (('"events": 1', '"events": 2'), ('"first": 1,', '"first": 2,'),
                             ('"reads": 0', '"reads": false'), ('"reads": 0', '"reads": 0, "reads": 0'),
                             (baseline.sha256(runner), "0"*64), ('"windows": [', '"windows": [null,')):
                with self.assertRaises(ValueError):
                    report(rows, [references[0], references[1].replace(old, new)])
            report(rows, references)
            inputs[1].write_text("changed")
            bad = subprocess.run([sys.executable, TABLE.with_name("baseline.py"), TABLE, runner, "java-1.21.8", *inputs,
                                  "--cpu", "8", "--runs", runs, "--resources", resources], text=True, capture_output=True)
            self.assertEqual(bad.returncode, 1)
            self.assertEqual(bad.stdout, "")
            self.assertIn("wrong check result", bad.stderr)

    def test_invalid_run_counts(self):
        for old, new in (("ticks=600", "ticks=0"), ("workers=1", "workers=-1")):
            self.rejected("summary", RUN.replace(old, new), reason=old.split("=")[0])


if __name__ == "__main__":
    unittest.main()
