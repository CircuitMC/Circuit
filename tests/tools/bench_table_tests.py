#!/usr/bin/env python3
"""Exercise the benchmark reports through their command line."""
import subprocess
import sys
import tempfile
import unittest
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
        for key in ("version", "engine", "mode", "trace", "seed", "rules", "packs", "input", "task_times"):
            for suffix in ("", f" {key}=1"):
                with self.subTest(key=key, suffix=suffix):
                    self.rejected("summary", RUN + f" {key}=0", RUN + suffix, reason=key)
        for old, new in (("ticks=600", "ticks=10"), ("loaded=16", "loaded=8"), ("wl=sample.wl", "wl=sample.ctrace")):
            self.rejected("summary", RUN, RUN.replace(old, new), reason=old.split("=")[0])

    def test_invalid_run_counts(self):
        for old, new in (("ticks=600", "ticks=0"), ("workers=1", "workers=-1")):
            self.rejected("summary", RUN.replace(old, new), reason=old.split("=")[0])


if __name__ == "__main__":
    unittest.main()
