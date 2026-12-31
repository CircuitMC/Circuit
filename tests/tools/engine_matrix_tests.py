#!/usr/bin/env python3
"""Independent negative checks for the cross-program engine gate."""
import sys
import tempfile
import unittest
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/gate"))
import engine_runs


class MatrixTest(unittest.TestCase):
    catalogue = """scenario clocks 5 4
fixture leaves_decay loot 1.21.8 1.21.4
fixture lamp_timing documented 1.21.8
open known_difference 1.21.8 1.21.4
"""

    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.directory = Path(work.name)
        self.rows = list(engine_runs.expected_rows(self.catalogue, "oracle"))

    def logs(self, rows):
        files = {}
        for index, (program, *fields) in enumerate(rows):
            path = self.directory / f"{program}-{index % 3}.log"
            files.setdefault((program, path), []).append("\t".join(["ENGINE_RUN", *fields]))
        for (_, path), lines in files.items():
            path.write_text("  unrelated test diagnostics\n" + "\n".join(lines) + "\n")
        return list(files)

    def test_reviewed_inputs(self):
        catalogue = (ROOT / "tools/gate/engine_inputs.txt").read_text()
        rows = list(engine_runs.expected_rows(catalogue, "oracle"))
        self.assertEqual(len(rows), len(set(rows)))
        self.assertEqual(Counter(r[0] for r in rows), {
            "evidence_tests": 725, "content_tests": 633, "simulation_tests": 210,
            "storage_tests": 49, "anvil_tests": 41})
        self.assertEqual(Counter(r[6] for r in rows), {"PASS": 1558, "UNSUPPORTED": 96, "KNOWN_MISMATCH": 4})
        for version, count in [("java-1.21.4", 235), ("java-1.21.8", 241)]:
            traces = [r for r in rows if r[2] == version and r[5].startswith("harness")]
            self.assertEqual(Counter(r[3] for r in traces), {"official": count, "none": count})
            self.assertEqual(sum(r[6] == "UNSUPPORTED" for r in traces), 32)

    def test_both_engines_must_replay_each_harness_trace(self):
        rows = list(engine_runs.expected_rows(self.catalogue, "strict"))
        for program, packs, result in (("content_tests", "official", "PASS"), ("evidence_tests", "none", "UNSUPPORTED")):
            for engine in ("strict", "oracle"):
                entry = (program, engine, "java-1.21.4", packs, "0", "harness-1.21.4/leaves_decay.ctrace", result, "1", "0")
                self.assertIn(entry, rows)
                with self.assertRaisesRegex(ValueError, "missing engine run"):
                    engine_runs.check(self.catalogue, self.logs([r for r in rows if r != entry]), "strict")

    def test_recovery_inputs_require_actual_restores(self):
        catalogue = "recovery example 11 6"
        full = list(engine_runs.expected_rows(catalogue, "strict"))
        rows = [row for row in full if row[5] == "example"]
        self.assertEqual({r[2] for r in rows}, {"java-1.21.4", "java-1.21.8"})
        self.assertEqual([r[-2:] for r in rows], [("0", "6")] * 2)
        with self.assertRaises(ValueError):
            list(engine_runs.expected_rows("recovery example 11 0", "strict"))
        with self.assertRaises(ValueError):
            invalid = [r[:-2] + ("1", "5") if r == rows[0] else r for r in full]
            engine_runs.check(catalogue, self.logs(invalid), "strict")

    def test_shards_can_finish_in_any_order(self):
        logs = self.logs(self.rows)
        self.assertEqual(engine_runs.check(self.catalogue, reversed(logs), "oracle"), sorted(self.rows))

    def test_missing_or_extra(self):
        for rows in (self.rows[:-1], self.rows + self.rows[:1], self.rows[:-1] + self.rows[:1], []):
            with self.assertRaises(ValueError):
                engine_runs.check(self.catalogue, self.logs(rows), "oracle")

    def test_wrong_identity_or_outcome(self):
        packed = ("content_tests", "oracle", "java-1.21.4", "official", "0",
                  "harness-1.21.4/leaves_decay.ctrace", "PASS", "1", "0")
        index = self.rows.index(packed)
        for field, value in enumerate(("evidence_tests", "strict", "java-1.21.8", "none", "1",
                                       "other.ctrace", "UNSUPPORTED", "0", "1")):
            rows = self.rows.copy()
            rows[index] = packed[:field] + (value,) + packed[field + 1:]
            with self.subTest(field=field), self.assertRaises(ValueError):
                engine_runs.check(self.catalogue, self.logs(rows), "oracle")

    def test_missing_strict_cannot_fall_back(self):
        with self.assertRaises(ValueError):
            engine_runs.check(self.catalogue, self.logs(self.rows), "strict")

    def test_bad_catalogue_and_bad_report(self):
        logs = self.logs(self.rows)
        for extra in ("scenario clocks 5 4", "fixture unknown loot 1.20", "scenario untested 5 0"):
            with self.assertRaises(ValueError):
                engine_runs.check(self.catalogue + extra, logs, "oracle")
        logs[0][1].write_text("ENGINE_RUN\toracle\n")
        with self.assertRaisesRegex(ValueError, "malformed"):
            engine_runs.check(self.catalogue, logs, "oracle")


if __name__ == "__main__":
    unittest.main()
