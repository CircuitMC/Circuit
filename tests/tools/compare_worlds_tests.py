#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""The world comparison on the recorded worlds and on lists in another order."""
import contextlib
import io
import sys
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/worlds"))
import compare_worlds

WORLDS = ROOT / "tests/fixtures/anvil"


def compare(before, after, *options):
    out = io.StringIO()
    with mock.patch.object(sys, "argv", ["compare_worlds.py", str(before), str(after), *options]), \
            contextlib.redirect_stdout(out):
        status = compare_worlds.main()
    return status, out.getvalue()


class CompareWorlds(unittest.TestCase):
    def test_a_world_equals_itself(self):
        for name in ("1.21.4", "1.21.8"):
            self.assertEqual(compare(WORLDS / name, WORLDS / name), (0, "0 differences in 0 fields\n"))

    def test_a_newer_release_renames_fields(self):
        status, text = compare(WORLDS / "1.21.4", WORLDS / "1.21.4-opened-by-1.21.8")
        self.assertEqual(status, 1)
        for line in ("gone zombie.HandItems x", "new zombie.equipment x1", "gone data/chunks.dat.data.Forced x1",
                     "new data/chunks.dat.data.tickets x1", "changed level.dat.Data.Version.Name x1"):
            self.assertIn("\n" + line, "\n" + text)
        _, text = compare(WORLDS / "1.21.4", WORLDS / "1.21.4-opened-by-1.21.8", "--skip", "zombie.*")
        self.assertNotIn(" zombie.HandItems", text)

    def test_named_entries_may_change_places(self):
        report = compare_worlds.Report([])
        speed, health = {"id": '"speed"', "base": "1.0d"}, {"id": '"health"', "base": "20.0d"}
        report.tags("here", "pig.attributes", [speed, health], [health, speed])
        self.assertFalse(report.found)
        report.tags("here", "pig.attributes", [speed, health], [health, dict(speed, base="1.0f")])
        self.assertEqual(list(report.found), [("changed", "pig.attributes[].base")])


if __name__ == "__main__":
    unittest.main()
