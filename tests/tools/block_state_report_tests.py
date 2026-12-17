#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Synthetic checks for the official report reader. No report files required."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

TOOLS = Path(__file__).resolve().parents[2] / "tools"
sys.path.insert(0, str(TOOLS))
from block_state_report import fingerprint, unique


def fixture():
    return {
        "minecraft:z": {"states": [{"id": 4, "default": True}]},
        "minecraft:a": {
            "properties": {"x": ["a", "b"], "c": ["0", "1"]},
            "states": [
                {"id": 3, "properties": {"x": "b", "c": "1"}},
                {"id": 2, "properties": {"x": "b", "c": "0"}},
                {"id": 0, "default": True, "properties": {"x": "a", "c": "0"}},
                {"id": 1, "properties": {"x": "a", "c": "1"}},
            ],
        },
    }


class BlockStateReport(unittest.TestCase):
    def test_explicit_wire_order_sorted_properties_and_default(self):
        table = (b"0\t1\tminecraft:a[c=0,x=a]\n"
                 b"1\t0\tminecraft:a[c=1,x=a]\n"
                 b"2\t0\tminecraft:a[c=0,x=b]\n"
                 b"3\t0\tminecraft:a[c=1,x=b]\n"
                 b"4\t1\tminecraft:z\n")
        expected = (2, 5, hashlib.sha256(table).hexdigest())
        self.assertEqual(fingerprint(fixture()), expected)
        other = json.loads(json.dumps(fixture(), sort_keys=True))
        other["minecraft:a"]["states"].reverse()
        other["minecraft:a"]["properties"]["x"].reverse()
        other["minecraft:a"]["definition"] = {"extra": 1}
        self.assertEqual(fingerprint(other), expected)

    def test_same_schema_different_wire_or_default(self):
        expected = fingerprint(fixture())
        for field in ("id", "default"):
            with self.subTest(field=field):
                blocks = fixture()
                a, b = blocks["minecraft:a"]["states"][2:]
                a[field], b[field] = b.get(field, False), a[field]
                self.assertNotEqual(fingerprint(blocks), expected)

    def test_duplicate_key_at_any_level(self):
        for raw in ('{"k":0,"k":0}', '{"k":[{"id":0,"id":1}]}', '{"k":{"v":0,"v":1}}'):
            with self.subTest(raw=raw), self.assertRaises(ValueError):
                json.loads(raw, object_pairs_hook=unique)

    def test_invalid_table(self):
        for change in (
            lambda b: b["states"][0].update(id=-1),
            lambda b: b["states"][0].update(id=False),
            lambda b: b["states"][0].update(id=3.0),
            lambda b: b["states"][0].update(id=4),
            lambda b: b["states"][0].update(id=6),
            lambda b: b["states"][0].update(default=True),
            lambda b: b["states"][2].update(default=False),
            lambda b: b["states"][2].update(default=1),
            lambda b: b["states"][0]["properties"].update(x="a"),
            lambda b: b["states"][0]["properties"].update(x="unknown"),
            lambda b: b["states"][0]["properties"].update(y="c"),
            lambda b: b["states"][0]["properties"].pop("c"),
            lambda b: b["states"].pop(),
            lambda b: b["properties"]["x"].append("b"),
            lambda b: b["properties"]["x"].append("unused"),
            lambda b: b["properties"].update(x=["a", None]),
            lambda b: b["properties"].update(x=["a", "bad,value"]),
            lambda b: b["properties"].update(x="ab"),
            lambda b: b["properties"].update(x=[]),
            lambda b: b.update(properties=None),
            lambda b: b["states"][0].pop("id"),
            lambda b: b["states"][0].update(properties=[]),
            lambda b: b["states"][0].update(extra=True),
        ):
            with self.subTest(line=change.__code__.co_firstlineno):
                blocks = fixture()
                change(blocks["minecraft:a"])
                with self.assertRaises(ValueError):
                    fingerprint(blocks)

    def test_bad_shape(self):
        for block in (None, {}, [], {"states": []}, {"states": {}}, {"states": [None]}):
            with self.subTest(block=block), self.assertRaises(ValueError):
                fingerprint({"minecraft:a": block})
        for name in ("other:a", "minecraft:", "minecraft:A", "minecraft:a[b]", "minecraft:a\n"):
            with self.subTest(name=name), self.assertRaises(ValueError):
                fingerprint({name: fixture()["minecraft:z"]})
        for blocks in (None, {}, []):
            with self.subTest(blocks=blocks), self.assertRaises(ValueError):
                fingerprint(blocks)

    def test_cli_prints_only_summary_and_reports_input_errors(self):
        with TemporaryDirectory() as folder:
            path = Path(folder) / "block report.json"
            cmd = [sys.executable, "-ISB", str(TOOLS / "block_state_report.py"), str(path)]
            path.write_text(json.dumps(fixture()), encoding="utf-8")
            result = subprocess.run(cmd, capture_output=True, text=True, check=True)
            self.assertEqual(result.stdout.split(), list(map(str, fingerprint(fixture()))))
            self.assertFalse(result.stderr)
            for raw in (b"{}", b'{"minecraft:a":{"states":[{"id":1,"id":0,"default":true}]}}',
                        b'{"minecraft:a":{"states":[{"id":0,"default":true}],"definition":NaN}}',
                        b'{"minecraft:a":{"states":[]}', b"\xff"):
                with self.subTest(raw=raw):
                    path.write_bytes(raw)
                    result = subprocess.run(cmd, capture_output=True, text=True)
                    self.assertEqual(result.returncode, 2)
                    self.assertFalse(result.stdout)
                    self.assertNotIn("Traceback", result.stderr)


if __name__ == "__main__":
    unittest.main()
