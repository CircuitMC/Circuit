# SPDX-License-Identifier: AGPL-3.0-only
"""Check that the client gate rejects partial or stale evidence."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/gate"))
import clients
import scenarios


def sha(value):
    return hashlib.sha256(value.encode()).hexdigest()


class Coverage(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.work = Path(work.name)

    def test_inventory(self):
        entries = clients.inventory(clients.LOCK)
        self.assertEqual(len(entries), 170)
        for suite in ("client/smoke", "client/showcase", "protocol/join-order", "replay/craft", "replay/v0-b"):
            self.assertEqual([c.version for c in entries if c.suite == suite], list(clients.VERSIONS))
        rows = clients.LOCK.read_text().splitlines()
        lock = self.work / "cases"
        for bad in (rows[:-1], rows[:-2], rows + [rows[1]], rows[:-1] + [rows[-1].replace("1.21.8", "1.21.9")]):
            lock.write_text("\n".join(bad))
            with self.assertRaises(ValueError):
                clients.inventory(lock)

    def test_client_steps(self):
        script = "wait_world\n# open the inventory\nquit\n"
        path = self.work / "smoke.report"
        path.with_suffix(".txt").write_text(script)
        report = "script smoke steps 2\nOK [0] wait_world\nOK [1] quit :: finished\ndone\n"
        path.write_text(report)
        clients.verify_report(path, 2, sha(script))
        with self.assertRaises(ValueError):
            clients.verify_report(path, 2, sha(script + " "))
        for bad in (report.replace("[1]", "[0]"), report.replace("quit", "skip"), report[:-5], report * 2):
            path.write_text(bad)
            with self.assertRaises(ValueError):
                clients.verify_report(path, 2, sha(script))

    def test_replay_audit(self):
        case = clients.Case("replay/craft", "1.21.8", 1, sha("input"), sha("frame\n"))
        server = self.work / "server"
        server.write_text("server")
        (self.work / "server.sha256").write_text(sha("server"))
        run = self.work / clients.key(case)
        run.mkdir()
        data = dict(version=case.version, suite="craft", steps=1, result="PASS", script=case.source,
                    sha256=case.expected)
        (run / "actual.out").write_text("frame\n")
        clients.dump(run / "result.json", data)
        clients.audit([case], self.work, server, {})
        self.assertEqual(len(json.loads((self.work / "passed.json").read_text())), 1)
        for field, value in (("result", "SKIP"), ("script", sha("bad")), ("version", "1.21.4"), ("steps", 2)):
            clients.dump(run / "result.json", {**data, field: value})
            with self.assertRaises(ValueError):
                clients.audit([case], self.work, server, {})
        clients.dump(run / "result.json", data)
        (run / "actual.out").write_text("other\n")
        with self.assertRaises(ValueError):
            clients.audit([case], self.work, server, {})
        with self.assertRaises(ValueError):
            clients.audit([], self.work, server, {})
        (run / "actual.out").write_text("frame\n")
        server.write_text("server2")
        with self.assertRaises(ValueError):
            clients.audit([case], self.work, server, {})

    def test_protocol_rechecks_reference(self):
        version = "1.21.4"
        case = clients.Case("protocol/test", version, 1, sha("input"), sha("correct"))
        (self.work / "expected").write_text("correct")
        path = self.work / "manifest"
        path.write_text(f"test {version} expected {case.expected} probe.js\n")
        manifest = scenarios.load_manifest(path, [version])
        (self.work / f"test-{version}.out").write_text("wrong")
        clients.dump(self.work / "result.json", dict(version=version, suite="test", steps=1,
                     result="PASS", reference=case.expected, sha256=sha("wrong")))
        with patch.dict(os.environ, CIRCUIT_REFERENCE_DIR=str(self.work)):
            with self.assertRaises(ValueError):
                clients.verify_case(case, self.work, manifest)

    def test_lighting_requires_reading_and_acknowledgement(self):
        script = "".join(f"log_light {n} 1 2\n" for n in range(14))
        measurements = [f"log_light {n} 1 2 :: block=1 sky=15" for n in range(14)]
        path = self.work / "light-check.report"
        path.with_suffix(".txt").write_text(script)
        readings = self.work / "samples.txt"
        readings.write_text("\n".join(measurements) + "\n")
        rows = "".join(f"OK [{i}] {reading}\nOK [{i}] log_light {i} 1 2\n"
                       for i, reading in enumerate(measurements))
        report = "script light-check steps 14\n" + rows + "done\n"
        path.write_text(report)
        clients.verify_report(path, 14, sha(script))
        path.write_text(report.replace("OK [2] log_light 2 1 2\n", ""))
        with self.assertRaises(ValueError):
            clients.verify_report(path, 14, sha(script))
        path.write_text(report)
        readings.write_text(readings.read_text().replace("sky=15", "sky=0"))
        with self.assertRaises(ValueError):
            clients.verify_report(path, 14, sha(script))

    def test_smoke_checks_both_restarts(self):
        text = "quit\n"
        case = clients.Case("client/smoke", "1.21.8", 1, sha(text), "-")
        data = dict(version=case.version, suite="smoke", steps=1, result="PASS", ticks=[10, 20, 30])
        for name in ["smoke", "reopen", "location"]:
            (self.work / (name + ".txt")).write_text(text)
            (self.work / (name + ".report")).write_text("script sample steps 1\nOK [0] quit\ndone\n")
        with patch.object(clients, "RESTART", {s: (1, sha(text)) for s in ("reopen", "location")}):
            clients.dump(self.work / "result.json", data)
            clients.verify_case(case, self.work, {})
            for ticks in ([1, 2], [10, 20, 20], [10, 1, 20], [0, 1, 2]):
                clients.dump(self.work / "result.json", {**data, "ticks": ticks})
                with self.assertRaises(ValueError):
                    clients.verify_case(case, self.work, {})
            clients.dump(self.work / "result.json", data)
            (self.work / "location.report").unlink()
            with self.assertRaises(FileNotFoundError):
                clients.verify_case(case, self.work, {})

    def test_no_partial_nightly(self):
        for flag in ("--trees", "--working-files", "--case"):
            result = subprocess.run(["bash", str(ROOT / "tools/gate/t3.sh"), flag, "debug"], capture_output=True)
            self.assertEqual(result.returncode, 2)
            self.assertIn(b"unsupported option", result.stderr)


if __name__ == "__main__":
    unittest.main()
