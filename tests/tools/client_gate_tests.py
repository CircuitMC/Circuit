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
        receipt = run / "inputs.sha256"
        receipt.write_text(sha("other"))
        with self.assertRaisesRegex(ValueError, "wrong server"):
            clients.audit([case], self.work, server, {})
        receipt.write_text(sha("server"))
        log = run / "server.log"
        start = f"Serving java-{case.version} strict offline at 127.0.0.1:25565 tick 0\n"
        history = start + "Stopped at tick 100\n"
        for bad in (start, history.replace(case.version, "1.21.4"), history.replace("tick 0", "tick 50"),
                    history + "FAULT tick 5: the turn of cow: error\n", history + "world recovery: The simulation cannot execute\n",
                    history + "Presentation mismatch for player 1\n"):
            log.write_text(bad)
            with self.assertRaises(ValueError):
                clients.audit([case], self.work, server, {})
            self.assertFalse((self.work / "passed.json").exists())
        log.write_text(history)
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

    def test_protocol_scratch_lifetime(self):
        case = clients.Case("protocol/test", "1.21.4", 1, sha("input"), sha("correct"))
        manifest = self.work / "manifest"
        manifest.write_text(f"test {case.version} expected {case.expected} probe.js\n")
        entry = scenarios.load_manifest(manifest, [case.version])["test", case.version]
        scratch = self.work / "scratch"
        scratch.mkdir()
        folder = self.work / "evidence"

        def interrupted(_, args, *rest):
            self.assertEqual(args.work.parent, scratch)
            self.assertTrue(args.work.is_dir())
            (args.work / "world").mkdir()
            raise ValueError("probe interrupted")

        with patch.dict(os.environ, CIRCUIT_PROBE_WORKDIR=str(scratch), CIRCUIT_PROBE_DIR=str(self.work),
                        CIRCUIT_REFERENCE_DIR=str(self.work), CIRCUIT_VANILLA_JAR_1_21_4=str(manifest)):
            with patch.object(scenarios, "run_one", interrupted), self.assertRaisesRegex(ValueError, "probe interrupted"):
                clients.run_protocol(case, entry, self.work / "server", folder, 25565)
        self.assertEqual(list(scratch.iterdir()), [])
        self.assertTrue((folder / "server.properties").is_file())
        self.assertFalse((folder / "result.json").exists())

    def test_drown_pit_has_solid_walls_and_audits_its_terrain(self):
        self.check_flat_probe("drown")

    def test_window_sync_has_a_solid_bucket_target_below_the_water(self):
        self.check_flat_probe("window-sync")

    def check_flat_probe(self, name):
        for version in clients.VERSIONS:
            with self.subTest(version=version, probe=name):
                case = clients.Case(f"protocol/{name}", version, 1, sha("input"), sha("correct"))
                path = self.work / "manifest"
                path.write_text(f"{name} {version} expected {case.expected} probe.js\n")
                (self.work / "expected").write_text("correct")
                manifest = scenarios.load_manifest(path, [version])
                folder = self.work / version

                def capture(entry, args, configs, port, results):
                    (folder / f"{name}-{version}.out").write_text("correct")
                    (folder / f"{name}-{version}.server.log").write_text(
                        f"Serving java-{version} strict offline at 127.0.0.1:{port} tick 0\nStopped at tick 10\n")
                    results.lines.append(("PASS", entry.step, "match"))

                jar = "CIRCUIT_VANILLA_JAR_" + version.replace(".", "_")
                env = {jar: str(path), "CIRCUIT_PROBE_DIR": str(self.work), "CIRCUIT_REFERENCE_DIR": str(self.work)}
                with patch.dict(os.environ, env), patch.object(scenarios, "run_one", capture):
                    clients.run_protocol(case, manifest[name, version], self.work / "server", folder, 25565)
                    saved = folder / "server.properties"
                    config = dict(row.split("=", 1) for row in saved.read_text().splitlines())
                    self.assertEqual(config.get("level-type"), "minecraft:flat")
                    layers = json.loads(config["generator-settings"])["layers"]
                    self.assertEqual([(x["block"], x["height"]) for x in layers], [
                        ("minecraft:bedrock", 1), ("minecraft:dirt", 2), ("minecraft:grass_block", 1)])
                    ordinary = clients.protocol_properties(version, "join-order")
                    self.assertNotIn("generator-settings=", ordinary)
                    self.assertNotIn("level-type=", ordinary)
                    clients.verify_case(case, folder, manifest)
                    saved.write_text(saved.read_text().replace("minecraft:dirt", "minecraft:air"))
                    with self.assertRaisesRegex(ValueError, "server configuration"):
                        clients.verify_case(case, folder, manifest)

    def test_protocol_rechecks_reference(self):
        version = "1.21.4"
        case = clients.Case("protocol/test", version, 1, sha("input"), sha("correct"))
        (self.work / "expected").write_text("correct")
        path = self.work / "manifest"
        path.write_text(f"test {version} expected {case.expected} probe.js\n")
        manifest = scenarios.load_manifest(path, [version])
        log = self.work / f"test-{version}.server.log"
        serving = f"Serving java-{version} strict offline at 127.0.0.1:25565 tick 0\n"
        log.write_text(serving + "Stopped at tick 10\n")
        (self.work / f"test-{version}.out").write_text("wrong")
        clients.dump(self.work / "result.json", dict(version=version, suite="test", steps=1,
                     result="PASS", reference=case.expected, sha256=sha("wrong")))
        with patch.dict(os.environ, CIRCUIT_REFERENCE_DIR=str(self.work)):
            with self.assertRaises(ValueError):
                clients.verify_case(case, self.work, manifest)

            log.write_text(serving)
            with self.assertRaisesRegex(ValueError, "incomplete protocol server history"):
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

    def test_game_launch_and_restart_identity(self):
        version = "1.21.8"
        case = clients.Case("client/showcase", version, 1, sha("quit\n"), "-")
        clients.dump(self.work / "result.json",
                     dict(version=version, suite="showcase", steps=1, result="PASS", start=1, stop=20))
        (self.work / "showcase.txt").write_text("quit\n")
        (self.work / "showcase.report").write_text("script sample steps 1\nOK [0] quit\ndone\n")
        launch = "[main/INFO] Loading Minecraft 1.21.8 with Fabric Loader 0.19\n"
        start = "Serving java-1.21.8 strict offline at 127.0.0.1:25565 tick 1\n"
        history = start + "Stopped at tick 20\n"
        client = self.work / "client.log"
        server = self.work / "server.log"
        server.write_text(history)
        for invalid in ("", launch * 2, launch.replace(version, "1.21.4")):
            client.write_text(invalid)
            with self.assertRaisesRegex(ValueError, "wrong client launch"):
                clients.verify_case(case, self.work, {})
        client.write_text(launch)
        for invalid in (start, history * 2, history.replace(version, "1.21.4"), history.replace("tick 1", "tick 3")):
            server.write_text(invalid)
            with self.assertRaises(ValueError):
                clients.verify_case(case, self.work, {})
        server.write_text(history)
        clients.verify_case(case, self.work, {})

    def test_light_check_requires_the_saved_tick(self):
        case = clients.Case("client/light-check", "1.21.4", 1, sha("input"), sha("readings"))
        previous = self.work / "client-light-build-1.21.4"
        check = self.work / clients.key(case)
        for root, start, stop in ((previous, 0, 112), (check, 113, 148)):
            root.mkdir()
            (root / "client.log").write_text("Loading Minecraft 1.21.4 with Fabric Loader 0.19\n")
            (root / "server.log").write_text(
                f"Serving java-1.21.4 strict offline at 127.0.0.1:25565 tick {start}\nStopped at tick {stop}\n")
        clients.dump(check / "result.json", dict(version=case.version, suite="light-check", steps=1,
                     result="PASS", start=113, stop=148, samples=14, sha256=case.expected))
        (check / "samples.txt").write_text("readings")
        with patch.object(clients, "verify_report"):
            with self.assertRaisesRegex(ValueError, "wrong lighting restart"):
                clients.verify_case(case, check, {})

    def test_smoke_checks_both_restarts(self):
        text = "quit\n"
        case = clients.Case("client/smoke", "1.21.8", 1, sha(text), "-")
        data = dict(version=case.version, suite="smoke", steps=1, result="PASS", ticks=[10, 20, 30])
        root = self.work / "smoke" / case.version
        for stage, tick in zip(("build", "reopen", "location"), data["ticks"]):
            (root / stage).mkdir(parents=True)
            (root / stage / "client.log").write_text(f"Loading Minecraft {case.version} with Fabric Loader 0.19\n")
            (root / stage / "server.log").write_text(
                f"Serving java-{case.version} strict offline at 127.0.0.1:25565 tick {tick - 10}\nStopped at tick {tick}\n")
        world = root / "world"
        world.mkdir()
        lines = ["circuit-world 2", f"bundle java-{case.version}", "rules circuit-reference-rules-v14"]
        data.update(manifest=lines[0], generations=[])
        for kind, tick, number in (("checkpoint", 30, 3), ("previous", 20, 2)):
            filename = f"gen-{tick:020d}-{number:010d}.bin"
            (world / filename).write_text(kind)
            lines.append(f"{kind} {filename} {sha(kind)}")
            data["generations"].append([kind, tick, number, sha(kind), 12])
        (world / "manifest").write_text("\n".join(lines) + "\n")
        for name in ["smoke", "reopen", "location"]:
            (self.work / (name + ".txt")).write_text(text)
            (self.work / (name + ".report")).write_text("script sample steps 1\nOK [0] quit\ndone\n")
        with patch.object(clients, "RESTART", {s: (1, sha(text)) for s in ("reopen", "location")}):
            clients.dump(self.work / "result.json", data)
            clients.verify_case(case, self.work, {})
            for field, value in [("manifest", "circuit-world 1"), ("ticks", [1, 2, 3]), ("generations", [])]:
                clients.dump(self.work / "result.json", {**data, field: value})
                with self.assertRaises(ValueError):
                    clients.verify_case(case, self.work, {})
            for ticks in ([1, 2], [10, 20, 20], [10, 1, 20], [0, 1, 2]):
                clients.dump(self.work / "result.json", {**data, "ticks": ticks})
                with self.assertRaises(ValueError):
                    clients.verify_case(case, self.work, {})
            clients.dump(self.work / "result.json", data)
            report = self.work / "location.report"
            report.write_text("script harness-1.21.4 steps 1\nOK [0] quit\ndone\n")
            with self.assertRaises(ValueError):
                clients.verify_case(case, self.work, {})
            report.unlink()
            with self.assertRaises(FileNotFoundError):
                clients.verify_case(case, self.work, {})

    def test_no_partial_nightly(self):
        for flag in ("--trees", "--working-files", "--case"):
            result = subprocess.run(["bash", str(ROOT / "tools/gate/t3.sh"), flag, "debug"], capture_output=True)
            self.assertEqual(result.returncode, 2)
            self.assertIn(b"unsupported option", result.stderr)


if __name__ == "__main__":
    unittest.main()
