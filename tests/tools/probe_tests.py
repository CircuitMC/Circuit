#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Checks the feature probes without a game server: a small program stands in for its console."""
import gzip
import hashlib
import json
import os
from pathlib import Path
import re
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch
import zipfile

ROOT = Path(__file__).resolve().parents[2]
TOOL = ROOT / "tools/probe"
sys.dont_write_bytecode = True
sys.path.insert(0, str(TOOL))
from probekit import UNREAD, ProbeError, Unsupported, compare, detect, nbt, probes, recording, runner, server, table, versions
from probekit.rcon import Rcon
from probe_scenes import SceneTests
from probekit import encounter, snbt
from probe_commands import Commands, dry
from survival_probes import Survival
from block_probes import SurvivalProbes
from probe_creatures import CreatureTopics
from probe_scene_tests import Scenes  # include the socket-free topic checks in the tool gate
from player_probe_tests import Dry as PlayerScenes

# Answers like the console of an official server. `crash` ends it, `trace` prints a stack trace.
CONSOLE = r'''#!/usr/bin/env python3
import re, sys
def say(text, level="INFO", thread="Server thread"): print(f"[00:00:00] [{thread}/{level}]: {text}", flush=True)
time = 100
say('Done (0.1s)! For help, type "help"')
for line in sys.stdin:
    line = line.strip()
    if line.startswith("say "): say("[Not Secure] [Server] " + line[4:])
    elif line == "time query gametime": say(f"The time is {time}")
    elif line.startswith("tick step "): time += int(line.split()[2]); say("Stepping")
    elif line == "tick freeze": say("The game is frozen")
    elif line == "stop": say("Stopping"); break
    elif line == "crash": sys.exit(139)
    elif line == "trace": say("An unexpected error occurred", "ERROR"); print("java.lang.Error\n\tat a.b(c)", flush=True); say("told")
    elif line.startswith("echo "): say(line[5:]); say("not mine", thread="Worker-1"); say("Can't keep up! Is it?", "WARN")
    elif line.startswith(("quiet", "seed", "gamerule")): pass
    else: say("Unknown or incomplete command, see below for error"); say(line + "<--[HERE]")
'''


def description(**changes):
    data = json.loads((TOOL / "versions" / "1.21.8.json").read_text())
    data.update(changes)
    return data


class Work(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.work = Path(work.name)

    def recorded(self, name="r", rows=(("a", "observed", 1),), failure=None, **header):
        path = self.work / f"{name}.jsonl"
        writer = recording.Writer(path, {"probe": "t/p", "revision": "1", "seed": 0, "samples": 1, "version": "9.9.9",
                                         "server": "official", **header})
        for case, status, value in rows:
            writer.row(case, status, value, value)
        writer.close(failure)
        return path

    def probe(self, data, script=None):
        topic = self.work / "topics" / "t"
        topic.mkdir(parents=True, exist_ok=True)
        base = {"schema": probes.SCHEMA, "title": "x", "families": ["V31"], "needs": ["console"], "requires": [],
                "minutes": 1, "seed": 0, "samples": 1}
        (topic / "p.json").write_text(json.dumps(base | data))
        if script:
            (topic / "p.py").write_text(script)
        return probes.Probe(topic / "p.json", self.work / "topics")

    def fake(self, **changes):
        """A version whose 'jar' and 'java' are ours."""
        java = self.work / "java"
        java.write_text(CONSOLE)
        java.chmod(0o755)
        jar = self.work / "server.jar"
        jar.write_bytes(b"not a jar")
        version = versions.Version(description(version="9.9.9", server_sha1=hashlib.sha1(b"not a jar").hexdigest(), **changes))
        return version, runner.Settings(self.work / "recordings", self.work / "work", {"9.9.9": jar}, java=str(java))


class Versions(Work):
    def test_descriptions(self):
        import probe
        known = versions.load()
        self.assertGreaterEqual(len(known), 2)
        for version in known.values():
            self.assertEqual(probe.manifest_problems(version), [], version)
        self.assertEqual(len({version.jar_variable for version in known.values()}), len(known))

    def test_only_descriptions_name_versions(self):
        """Adding a version must not need a search through probes and library."""
        for path in sorted(TOOL.rglob("*")):
            inside = path.relative_to(TOOL).parts
            if not path.is_file() or inside[0] == "versions" or path.suffix == ".md" or "__pycache__" in inside:
                continue
            text = path.read_text()
            self.assertIsNone(re.search(r"\b1\.\d\d\.\d|\b1_\d\d_\d", text), path)
            if inside[0] == "topics":
                self.assertNotRegex(text, r"version\.(protocol|version|data_version)|str\(version\)", path)

    def test_every_question_is_answered(self):
        for table_name in ("capabilities", "forms", "names", "paths"):
            data = description()
            key = next(iter(data[table_name]))
            for broken in ({k: v for k, v in data[table_name].items() if k != key}, data[table_name] | {"surprise": True}):
                with self.assertRaises(ProbeError, msg=table_name):
                    versions.Version(data | {table_name: broken})
        for changes in ({"forms": description()["forms"] | {"item": "nonsense"}}, {"protocol": "772"}, {"schema": "x"},
                        {"capabilities": description()["capabilities"] | {"happy_ghast": "yes"}}, {"extra": 1}):
            with self.assertRaises(ProbeError):
                versions.Version(description(**changes))

    def test_a_misspelled_question_is_an_error(self):
        version = versions.Version(description())
        for question in (lambda: version.can("hapy_ghast"), lambda: version.form("txt"), lambda: version.missing(["!nope"]),
                         lambda: version.name("rule", "nope"), lambda: version.fill("${rule:nope}")):
            with self.assertRaises(ProbeError):
                question()

    def test_notations(self):
        new = versions.Version(description())
        old = versions.Version(description(forms=new.forms | {"text_component": "json_string", "item": "tag"}))
        self.assertEqual((new.fill("{N:${text:a b}}"), old.fill("{N:${text:a b}}")), ('{N:"a b"}', "{N:'\"a b\"'}"))
        self.assertEqual(new.item("stone", 2, {"damage": "3"}), '{id:"minecraft:stone",count:2,components:{"minecraft:damage":3}}')
        self.assertEqual(old.item("stone", 2), '{id:"minecraft:stone",Count:2b}')
        with self.assertRaises(ProbeError):
            old.item("stone", 1, {"damage": "3"})
        self.assertEqual(new.missing(["tick_command", "!happy_ghast"]), "!happy_ghast")

    def test_a_new_version_is_one_file(self):
        (self.work / "9.9.9.json").write_text(json.dumps(description(version="9.9.9", protocol=9999, manifest=None,
                                                                     circuit_bundle=None)))
        added = versions.load(self.work)["9.9.9"]
        for probe in probes.load().values():
            self.assertIsNone(added.missing(probe.requires))
        with self.assertRaises(ProbeError):
            server.CircuitServer(added, self.work / "s", "/bin/true", self.work / "no.jar", port=25565)

    def test_detect(self):
        class Fake:
            refused = ("happy_ghast", "bold:1b", "probe_no_such_command")

            def ask(self, command):
                if "no_such_pack" in command or "trade" in command:
                    return ["Unknown data pack 'x'"]
                return [command + server.REFUSED] if any(word in command for word in self.refused) else []
        version = versions.Version(description())
        wrong = {what: (a, b) for what, a, b in detect.detect(version, Fake(), versions.catalogue()) if a != b}
        self.assertEqual(wrong, {"capability happy_ghast": (True, False), "form text_component": ("snbt", "json_string"),
                                 "capability entity_component_predicates": (True, False),
                                 "feature pack trade_rebalance": (True, False)})
        Fake.refused = ()
        with self.assertRaises(ProbeError):
            detect.detect(version, Fake(), versions.catalogue())


class Definitions(Work):
    def test_shipped_probes(self):
        families = {family["id"] for family in json.loads((ROOT / "compatibility/ledger.json").read_text())["families"]}
        catalogue = versions.catalogue()["capabilities"]
        known = probes.load()
        self.assertTrue(known)
        for probe in known.values():
            self.assertLessEqual(set(probe.families), families, probe.id)
            for conditions in [probe.requires] + [case.get("requires", []) for case in probe.data.get("cases", [])]:
                self.assertLessEqual({name.lstrip("!") for name in conditions}, set(catalogue), probe.id)
            if probe.script:
                compile(probe.script.read_text(), str(probe.script), "exec")

    def test_circuit_experiment(self):
        version = versions.Version(description())
        settings = runner.Settings(self.work, self.work, {str(version): self.work / "jar"}, circuit=__file__, port=25565)
        probe = probes.load()["villages/stock_rebalance"]
        with patch.object(server, "language", return_value={}), patch.object(server.CircuitServer, "launch"):
            instance = settings.server("circuit", version, probe, self.work / "s")
            instance.pack("extra", {})
            instance.start()
        lines = (instance.directory / "circuit.properties").read_text().splitlines()
        self.assertIn("builtin-pack=trade_rebalance", lines)
        self.assertTrue(any(line.startswith("data-pack=") and line.endswith("/extra") for line in lines))

    def test_broken_definitions(self):
        ask = {"ask": ["seed"], "cases": [{"name": "a"}]}
        self.probe(ask)
        for data in ({}, ask | {"families": ["V37"]}, ask | {"families": []}, ask | {"needs": ["luck"]}, ask | {"samples": 0},
                     ask | {"cases": [{"name": "a"}, {"name": "a"}]}, ask | {"colour": 1}, ask | {"seed": "0"}):
            with self.assertRaises(ProbeError, msg=data):
                self.probe(data)

    def test_sources(self):
        source = self.work / "topics" / "t" / "shared.py"
        definition = {"ask": ["seed"], "cases": [{"name": "a"}], "sources": ["shared.py"]}
        with self.assertRaises(ProbeError):
            self.probe(definition)
        source.write_text("first = 1")
        probe = self.probe(definition)
        first = probe.revision
        source.write_text("first = 2")
        self.assertNotEqual(first, probe.revision)

    def test_revision_follows_the_files(self):
        first = self.probe({"ask": ["seed"], "cases": [{"name": "a"}]}).revision
        self.assertNotEqual(first, self.probe({"ask": ["seed"], "cases": [{"name": "b"}]}).revision)


class Encounters(Work):
    def test_shots(self):
        for version in versions.load().values():
            tree = Commands(version)
            with self.assertRaises(AssertionError):
                tree.check("execute as @e[type=cow] run setblock 0 1 stone")
            with self.assertRaises(AssertionError):
                tree.check("summon no_such_creature 0 1 0")
            with self.assertRaises(AssertionError):
                tree.check("setblock 0 1 0 piston[facing=sideways]")
            with self.assertRaises(AssertionError):
                tree.check("place feature minecraft:missing_tree 0 1 0")
            with self.assertRaises(AssertionError):
                tree.check("execute if entity @e[distance=near]")
            with self.assertRaises(AssertionError):
                tree.check("give alice ominous_bottle[ominous_bottle_amplifier=5]")
            with self.assertRaises(AssertionError):
                tree.check("execute if block 0 1 2 stone run")
            self.assertEqual(len(dry(probes.load()["creatures/lightning"], version, tree)), 16)

    def test_blasts(self):
        known = probes.load()
        for version in versions.load().values():
            tree = Commands(version)
            self.assertEqual(len(dry(known["creatures/blast_drops"], version, tree)), 192)
            self.assertEqual(len(dry(known["creatures/blast_credit"], version, tree, spawns=["fireball"])), 112)

    def test_wither(self):
        known = probes.load()
        for version in versions.load().values():
            tree = Commands(version)
            self.assertEqual(len(dry(known["creatures/wither_charge"], version, tree, {"wither": [{}]})), 34)
            self.assertEqual(len(dry(known["creatures/wither_combat"], version, tree, spawns=["wither"])), 88)

    def test_cages(self):
        known = probes.load()
        for version in versions.load().values():
            tree = Commands(version)
            count = 70 + 2 * (3 * (1 + 8 + 1) + (3 if version.can("farm_variants") else 1))
            self.assertEqual(len(dry(known["trials/cages"], version, tree, spawns=["cow", "pig", "chicken"])), count)

    def test_trials(self):
        from unittest.mock import patch
        known = probes.load()
        for version in versions.load().values():
            tree = Commands(version)
            self.assertEqual(len(dry(known["trials/omens"], version, tree, {"zombie": [{}], "cooldown": 1})), 32)
            self.assertEqual(len(dry(known["trials/combat"], version, tree, spawns=["bogged"])), 49)
            world = type("World", (), {"world": ROOT / "tests/fixtures/anvil" / str(version), "setup": lambda *_: None})
            devices = encounter.devices(world, "trial_spawner", "vault")
            vault = next(d for d in devices if d["id"] == "minecraft:vault")
            devices.append(dict(vault, config={"key_item": {"id": "minecraft:ominous_trial_key"}}))
            with patch.object(encounter, "devices", return_value=devices):
                def frame(t, ticks):
                    return {"cage": {"registered_players": [[1, 2, 3, 4]]},
                            "vault": {"server_data": {"items_to_eject": [{}] * (2 if ticks == 16 else 1)}}}
                self.assertEqual(len(dry(known["trials/chamber"], version, tree, frame)), 9)

    def test_end(self):
        known = probes.load()
        for version in versions.load().values():
            tree = Commands(version)
            frame = {"ender_dragon": [{"DragonPhase": 5, "Health": 0, "Pos": [0, 70, 0]}], "area_effect_cloud": [{}],
                     "end_crystal": [{"beam_target": [40, 70, 0]}] * 4}

            def dying(t, ticks):
                # Selectors pass over the dragon at the end of the interval of 32 ticks in which its death begins.
                return {k: v for k, v in frame.items() if k != "ender_dragon"} if ticks == t == 32 else frame
            for topic, cases in (("fight", 4), ("ritual", 6)):
                self.assertEqual(len(dry(known["end/" + topic], version, tree, dying, spawns=["ender_dragon"])), cases)

    def test_garden(self):
        known = probes.load()
        for version in versions.load().values():
            tree = Commands(version)
            frame = {"heart": {"creaking": [1, 2, 3, 4]}}
            self.assertEqual(len(dry(known["creatures/creaking"], version, tree, frame, spawns=["creaking"])), 9)
            count = 132 if version.can("spring_plants") else 60
            self.assertEqual(len(dry(known["blocks/pale_garden"], version, tree)), count)

    def test_storms_and_skulls(self):
        known = probes.load()
        for version in versions.load().values():
            tree = Commands(version)
            self.assertEqual(len(dry(known["worlds/storms"], version, tree)), 72)
            self.assertEqual(len(dry(known["creatures/wet_skull"], version, tree)), 8)

    def test_borders(self):
        for version in versions.load().values():
            count = 66 if version.can("spring_plants") else 62
            self.assertEqual(len(dry(probes.load()["worlds/borders"], version, Commands(version))), count)

    def test_outer_islands(self):
        known = probes.load()
        for version in versions.load().values():
            tree = Commands(version)
            self.assertEqual(len(dry(known["end/shulkers"], version, tree)), 134)
            self.assertEqual(len(dry(known["end/chorus"], version, tree)), 134)
            self.assertEqual(len(known["end/chorus"].module().layout("dense")[0]), 381)

    def test_end_travel(self):
        from unittest.mock import patch
        known = probes.load()
        for version in versions.load().values():
            tree = Commands(version)
            frame = {"item_frame": [{"Item": {"id": "minecraft:elytra"}, "Pos": [5, 90, 5], "UUID": [1, 2, 3, 4]}]}
            distances = {"origin": 96, "east": 0, "south": 135}
            with patch.object(nbt, "read", return_value={"data": {"contents": {"city": {"ranges": distances}}}}):
                self.assertEqual(len(dry(known["end/ship"], version, tree, frame, spawns=["item_frame"])), 1)
            gates = {side: {"exit_portal": [x, 80, 0]} for side, x in (("east", 1024), ("west", -1024))}
            self.assertEqual(len(dry(known["end/portals"], version, tree, gates)), 8)

    def test_readouts(self):
        for version in versions.load().values():
            root = ROOT / "tests/fixtures"
            world = type("World", (), {"world": root / "anvil" / str(version)})
            chunks = list(encounter.chunks(world))
            kinds = {e["id"] for chunk in chunks for e in chunk.get("block_entities", [])}
            self.assertLessEqual({"minecraft:vault", "minecraft:trial_spawner", "minecraft:creaking_heart"}, kinds)
            entities = [e["id"] for chunk in encounter.chunks(world, "DIM1", "entities") for e in chunk["Entities"]]
            self.assertIn("minecraft:end_crystal", entities)
            self.assertIn("DragonFight", nbt.read(world.world / "level.dat")["Data"])
            path = world.world / version.path("command_storage").format(namespace="ev")
            self.assertIn("one", nbt.read(path)["data"]["contents"])
            self.assertIn("wither_skull", encounter.damage_types(version).values())
            lines = (root / f"probes/loot/kept_data-{version}.jsonl").read_text().splitlines()
            rows = [json.loads(line)["value"] for line in lines[1:]]
            self.assertEqual({encounter.passed(row["bees"]) for row in rows if "bees" in row}, {True, False})
            chest = next(row["before"][0] for row in rows if row["before"] and snbt.read(row["before"][0]).get("Items"))
            self.assertIn("Items", snbt.answer(["Block has the following block data: " + chest]))
            lines = (root / f"commands/sdata-{version}.txt").read_text().splitlines()
            index = lines.index("> data get entity @e[tag=a11,limit=1] UUID")
            reply = snbt.read(lines[index + 1].removeprefix("< "))
            self.assertEqual(reply["translate"], "commands.data.entity.query")
            line = server.render(reply, {reply["translate"]: "%s has the following entity data: %s"})
            self.assertEqual(snbt.answer([line]), [1, 2, 3, 4])
        for lines in ([], ["Unknown command"], ["No entity was found"], ["That position is not loaded"]):
            with self.assertRaises(ProbeError):
                encounter.passed(lines)

    def test_tick_delimiters(self):
        class Client:
            name, entity = "alice", 5

            def rows(self):
                return [("rx", "damage_event", {"entityId": 5}), ("rx", "system_chat", {"content": encounter.MARK}),
                        ("rx", "spawn_entity", {"type": 1, "entityId": 8}), ("rx", "entity_destroy", {"entityIds": [8]})]
        watch = encounter.Watch.__new__(encounter.Watch)
        watch.kinds, watch.latest = {1: "witch"}, {}
        events = watch.packets(Client(), 1, False)["events"]
        self.assertEqual([e[0] for e in events], [0, 1, 1])
        self.assertEqual(events[1][2]["type"], "witch")
        self.assertEqual(watch.latest, {"witch": 8})
        with self.assertRaises(ProbeError):
            watch.packets(Client(), 2, False)

    def test_wait_for_interior(self):
        class Map:
            steps = 0

            def answers(self, commands, asking=False):
                self.commands = commands
                return [["Test failed" if " 0 64 0" in cmd and not self.steps else "Test passed"] for cmd in commands]

            def step(self, ticks):
                self.steps += ticks

        world = Map()
        encounter.loaded(world, "the_end", -1, -1, 16, 16)
        self.assertEqual(world.commands, ["execute in the_end if loaded 0 64 0"])
        self.assertEqual(world.steps, 20)


class Recordings(Work):
    def test_damage_is_a_failure(self):
        path = self.recorded(rows=(("a", "observed", 1), ("b", "unsupported", "no")))
        self.assertIsNone(recording.read(path).failure)
        lines = path.read_text().splitlines()
        damaged = {"no end": lines[:-1], "a row is missing": lines[:1] + lines[2:], "a row twice": lines[:2] + lines[1:],
                   "no header": lines[1:], "cut": lines[:-1] + [lines[-1][:9]], "after the end": lines + lines[1:2],
                   "status": [line.replace("unsupported", "fine") for line in lines], "empty": []}
        for name, text in damaged.items():
            path.write_text("\n".join(text))
            self.assertIsNotNone(recording.read(path).failure, name)
        self.assertEqual(recording.read(self.work / "absent").failure, "no recording")
        self.assertEqual(recording.read(self.recorded(failure="crash")).failure, "crash")
        self.assertIsNotNone(recording.read(self.recorded(rows=())).failure)

    def test_an_unfinished_run_leaves_the_old_recording(self):
        path = self.recorded()
        writer = recording.Writer(path, {})
        self.assertIsNone(recording.read(path).failure)
        with self.assertRaises(ProbeError):
            writer.row("a", "good")
        writer.row("a", "observed", 1)
        with self.assertRaises(ProbeError):
            writer.row("a", "observed", 1)
        writer.close("stopped")
        self.assertEqual(recording.read(path).failure, "stopped")

    def judge(self, official, circuit, tolerance=0, **header):
        return compare.compare(recording.read(self.recorded("o", official)),
                               recording.read(self.recorded("c", circuit, server="circuit", **header)), tolerance)

    def test_results(self):
        one = (("a", "observed", [1, 2.0]),)
        self.assertEqual(self.judge(one, one).kind, "same")
        self.assertEqual(self.judge(one, (("a", "observed", [1, 2.1]),)).cases[0][2:], ("differs", "[1]: 2.0 against 2.1"))
        self.assertEqual(self.judge(one, (("a", "observed", [1, 2.1]),), 0.2).kind, "same")
        self.assertEqual(self.judge(one, (("a", "unsupported", "no"),)).kind, "unsupported")
        self.assertEqual(self.judge(one, (("a", "failed", "timeout"),)).kind, "failed")
        self.assertEqual(self.judge(one, (("*", "unsupported", "no"),)).counts()["unsupported"], 1)
        self.assertEqual(self.judge((("a", "not-applicable", "x"),), (("a", "not-applicable", "x"),)).kind, "not-applicable")

    def test_nothing_unproven_is_the_same(self):
        one = (("a", "observed", 1),)
        two = one + (("b", "observed", 1),)
        self.assertEqual(self.judge(two, one).kind, "failed")
        self.assertEqual(self.judge(one, two).kind, "failed")
        for header in ({"revision": "2"}, {"seed": 1}, {"samples": 2}, {"probe": "t/q"}, {"version": "9.9.8"}):
            self.assertEqual(self.judge(one, one, **header).kind, "failed", header)
        official = recording.read(self.recorded("o"))
        self.assertEqual(compare.compare(official, recording.read(self.work / "absent")).kind, "failed")
        self.assertEqual(compare.compare(recording.read(self.recorded("c", server="circuit")), official).kind, "failed")
        broken = recording.read(self.recorded("x", failure="crash", server="circuit"))
        self.assertEqual(compare.compare(official, broken).kind, "failed")

    def test_differences(self):
        for a, b in ((1, True), ([1], [1, 1]), ({"a": 1}, {}), ("a", "b"), (None, 0), (float("nan"), 1.0), (1, "1")):
            self.assertIsNotNone(compare.first_difference(a, b, 5.0), (a, b))
        self.assertIsNone(compare.first_difference({"a": [1, None, "x"]}, {"a": [1.0, None, "x"]}))

    def test_state_before_the_first_tick(self):
        gap = [0, UNREAD]
        for official, circuit, same in (
                ([[0, "a"], [1, "b"]], [gap, [1, "b"]], True), ([[0, "a"], [3, "b"]], [gap, [1, "a"], [3, "b"]], True),
                ([[0, "a"]], [gap, [1, "a"]], True), ([[0, "a"]], [gap, [1, "b"]], False),
                ([[0, "a"], [1, "b"]], [gap, [1, "a"]], False), ([[0, "a"], [2, "b"]], [gap, [1, "b"]], False),
                ([[0, "a"]], [gap], False), ([[0, "a"]], [[0, "b"]], False)):
            found = compare.first_difference({"x": official}, {"x": circuit})
            self.assertEqual(found is None, same, (official, circuit, found))

    def test_table(self):
        probe = self.probe({"ask": ["seed"], "cases": [{"name": "a"}], "requires": ["happy_ghast"]})
        new = versions.Version(description(version="9.9.9"))
        old = versions.Version(description(version="9.9.8", capabilities=new.capabilities | {"happy_ghast": False}))
        known, root = {"9.9.8": old, "9.9.9": new}, self.work / "recordings"

        def write(kind, rows, failure=None, revision=probe.revision):
            writer = recording.Writer(runner.location(root, kind, new, probe),
                                      {"probe": probe.id, "revision": revision, "seed": 0, "samples": 1, "version": "9.9.9", "server": kind})
            for row in rows:
                writer.row(*row)
            writer.close(failure)

        def result():
            built = table.build({probe.id: probe}, known, root, {"V31": "Commands", "V32": "Other"})
            text = table.markdown(built)
            self.assertIn("no probe", text)
            cells = [family["versions"] for family in built["families"]]
            self.assertEqual((cells[0]["9.9.8"]["result"], cells[1]["9.9.9"]["result"]), ("not-applicable", "no-probe"))
            return cells[0]["9.9.9"]["result"]
        self.assertEqual(result(), "not-run")
        write("official", [("a", "observed", 1)])
        self.assertEqual(result(), "not-run")
        write("circuit", [("a", "observed", 1)])
        self.assertEqual(result(), "same")
        write("circuit", [("a", "observed", 1)], "crash")
        self.assertEqual(result(), "failed")
        write("circuit", [("a", "unsupported", None, "no")])
        self.assertEqual(result(), "unsupported")
        for kind in ("official", "circuit"):
            write(kind, [("a", "observed", 1)], revision="old")
        self.assertEqual(result(), "failed")


class Runs(Work):
    def run_probe(self, data, script=None, **changes):
        version, settings = self.fake(**changes)
        result = runner.run(self.probe(data, script), version, "official", settings)
        self.assertEqual(list((self.work / "work").glob("t-p-*")), [], "the run's directory was not removed")
        return result

    def test_data_only(self):
        cases = [{"name": "a", "word": "x"}, {"name": "b", "word": {"k": [1]}}, {"name": "c", "requires": ["!happy_ghast"]},
                 {"name": "d", "word": "x", "setup": ["nonsense"]}, {"name": "e", "word": "x", "setup": ["?echo Could not do it"]},
                 {"name": "f"}]
        result = self.run_probe({"needs": ["console", "ticks"], "ask": ["echo ${word}", "quiet"], "cases": cases})
        self.assertIsNone(result.failure)
        status = {case: row["status"] for (case, _), row in result.rows.items()}
        self.assertEqual(status, {"a": "observed", "b": "observed", "c": "not-applicable", "d": "failed", "e": "observed", "f": "failed"})
        self.assertEqual(result.rows["a", 0]["value"], [["x"], []])
        self.assertEqual(result.rows["b", 0]["value"], [['{"k":[1]}'], []])
        self.assertEqual(len(result.header["identity"]), 40)

    def test_silence_is_no_observation(self):
        result = self.run_probe({"ask": ["quiet"], "cases": [{"name": "a"}]})
        self.assertEqual(result.rows["a", 0]["status"], "failed")

    def test_script(self):
        result = self.run_probe({"needs": ["ticks"], "samples": 2}, """
from probekit import Unsupported
def refuse(): raise Unsupported("not here")
def run(context):
    s = context.server
    before = s.game_time(); s.step(7)
    for sample in range(context.probe.samples):
        context.case("time", lambda: s.game_time() - before, sample=sample)
    context.case("trace", lambda: s.ask("trace"))
    context.case("refused", refuse)
    context.case("nothing", lambda: None)
""")
        self.assertIsNone(result.failure)
        self.assertEqual([result.rows["time", n]["value"] for n in (0, 1)], [7, 7])
        self.assertEqual(result.rows["trace", 0]["value"], ["An unexpected error occurred", "told"])
        self.assertEqual((result.rows["refused", 0]["status"], result.rows["nothing", 0]["status"]), ("unsupported", "failed"))

    def test_failures(self):
        crash = self.run_probe({"ask": ["crash"], "cases": [{"name": "a"}, {"name": "b"}]})
        self.assertIn("status 139", crash.failure)
        mistake = self.run_probe({}, "def run(context):\n    context.case('a', lambda: 1)\n    raise KeyError('x')\n")
        self.assertIn("KeyError", mistake.failure)
        version, settings = self.fake()
        settings.jars["9.9.9"].write_bytes(b"another")
        empty = self.probe({}, "def run(context): pass")
        self.assertIn("is not the one", runner.run(empty, version, "official", settings).failure)
        settings.jars.clear()
        self.assertIn("no jar", runner.run(empty, version, "official", settings).failure)
        self.assertIn("--circuit", runner.run(empty, version, "circuit", settings).failure)

    def test_a_crash_of_the_tool_is_a_failed_run(self):
        version, settings = self.fake()
        crash = self.probe({}, "import os\ndef run(context):\n    context.case('a', lambda: 1)\n    if os.path.exists('%s'): os.kill(os.getpid(), 11)\n"
                           % (self.work / "crash"))
        self.assertIsNone(runner.run_apart(crash, version, "official", settings).failure)
        (self.work / "crash").touch()
        self.assertIn("status -11", runner.run_apart(crash, version, "official", settings).failure)

    def test_two_runs_of_one_recording(self):
        version, settings = self.fake()
        probe = self.probe({}, "def run(context):\n    context.case('a', lambda: 1)\n")
        path = runner.location(settings.recordings, "official", version, probe)
        with runner.one_run(path):
            with self.assertRaisesRegex(ProbeError, "another run"):
                runner.run_apart(probe, version, "official", settings)
            self.assertFalse(path.exists())
        self.assertIsNone(runner.run_apart(probe, version, "official", settings).failure)

    def test_whole_probe_not_applicable(self):
        version, settings = self.fake()
        settings.jars.clear()   # nothing has to be started to know this
        result = runner.run(self.probe({"requires": ["!tick_command"], "ask": ["x"], "cases": []}), version, "official", settings)
        self.assertEqual(result.rows["*", 0]["status"], "not-applicable")

    def test_only_the_own_server_ends(self):
        version, settings = self.fake()
        other = subprocess.Popen([settings.java], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, start_new_session=True)
        self.addCleanup(other.wait)
        self.addCleanup(other.stdin.close)
        with settings.server("official", version, self.probe({"ask": ["x"], "cases": []}), self.work / "s") as running:
            mine = running.process
        self.assertEqual(mine.returncode, 0)
        self.assertIsNone(other.poll())

    def test_circuit_refuses_a_world(self):
        version, _ = self.fake()
        jar = self.work / "game.jar"
        with zipfile.ZipFile(jar, "w") as file:
            file.writestr(version.path("language"), "{}")
        for text, status, error in (("circuit-server: a flat world needs a solid top layer", 1, Unsupported),
                                    ("circuit-server: anything", 139, ProbeError), ("Killed", 1, ProbeError)):
            binary = self.work / "circuit"
            binary.write_text(f"#!/bin/sh\necho '{text}'\nexit {status}\n")
            binary.chmod(0o755)
            circuit = server.CircuitServer(version, self.work / f"c{status}{len(text)}", binary, jar)
            with self.assertRaises(error):
                with circuit:
                    pass

    def test_circuit_refusals_and_silence(self):
        version, _ = self.fake()
        jar = self.work / "game.jar"
        with zipfile.ZipFile(jar, "w") as file:
            file.writestr(version.path("language"), json.dumps({
                "commands.pass": "Test passed", "commands.fail": "Test failed", "commands.any": "%s",
                "arguments.nothing": "Found no elements matching %s"}))
        circuit = server.CircuitServer(version, self.work / "c", "/bin/true", jar)
        said = []

        class Operator:
            send = staticmethod(lambda *_, **__: None)
            skip = staticmethod(lambda: None)
            rows = staticmethod(lambda: [["rx", "system_chat", {"content": content}] for content in said])
        circuit.operator = Operator
        for refusal in ([], [{"text": "Unsupported block data query.", "color": "red"}]):
            said[:] = refusal
            with self.assertRaises(Unsupported):
                circuit.ask("data get block 0 0 0")
        said[:] = []
        circuit.setup("setblock 0 0 0 stone")
        for answer, text in (({"translate": "commands.pass"}, "Test passed"), ({"text": "Test passed"}, "Test passed"),
                             ({"text": "Test failed", "color": "red"}, "Test failed"),
                             ({"translate": "commands.fail", "color": "red"}, "Test failed"),
                             ({"text": "Found no elements matching x", "color": "red"}, "Found no elements matching x")):
            said[:] = [answer]
            self.assertEqual(circuit.ask("execute if block 0 0 0 stone"), [text])


class CommandCases(unittest.TestCase):
    def test_pack_players_and_own_questions(self):
        data = {"players": ["alice"], "pack": {"predicate:t/a.json": []}, "ask": ["use ${id} ${base}"],
                "case_files": {"item_modifier:t/${id}.json": "modifier"},
                "cases": [{"name": "one", "base": "x", "modifier": {"count": 2}}, {"name": "two", "ask": ["other ${id}"]},
                          {"name": "three", "requires": ["happy_ghast"], "modifier": 1}]}
        version = versions.Version(description())
        version.data["capabilities"]["happy_ghast"] = False
        packs, joined, rows = {}, [], {}

        class Server:
            pack = staticmethod(lambda name, files: packs.update(files))
            join, setup = staticmethod(joined.append), staticmethod(lambda *commands: None)
            ask = staticmethod(lambda command: [command])

        class Context:
            probe = type("Probe", (), {"samples": 1})
            server = Server

            def case(self, name, function, requires, sample):
                rows[name] = None if version.missing(requires) else function()
        context = Context()
        context.data, context.version = data, version
        probes.install_pack(context)
        probes.ask_cases(context)
        self.assertEqual(packs, {"predicate:t/a.json": [], "item_modifier:t/c0.json": {"count": 2}})
        self.assertEqual(joined, ["alice"])
        self.assertEqual(rows, {"one": [["use c0 x"]], "two": [["other c1"]], "three": None})


class Formats(Work):
    def test_nbt(self):
        text = lambda s: struct.pack(">H", len(s)) + s.encode()
        inner = b"\x0a" + text("") + b"\x01" + text("b") + b"\xff" + b"\x09" + text("l") + b"\x06" + struct.pack(">i2d", 2, .5, 1) + \
            b"\x0b" + text("i") + struct.pack(">i2i", 2, 7, -7) + b"\x08" + text("s") + text("x") + b"\0"
        path = self.work / "f"
        for data in (inner, gzip.compress(inner)):
            path.write_bytes(data)
            self.assertEqual(nbt.read(path), {"b": -1, "l": [.5, 1.0], "i": [7, -7], "s": "x"})
        with self.assertRaises((ValueError, struct.error)):
            nbt.parse(inner[:-4])

    def test_rcon(self):
        listener = socket.create_server(("127.0.0.1", 0))
        self.addCleanup(listener.close)

        def serve():
            for _ in range(2):
                peer, _ = listener.accept()
                with peer, peer.makefile("rwb") as stream:
                    while (head := stream.read(4)):
                        data = stream.read(struct.unpack("<i", head)[0])
                        number, kind = struct.unpack("<ii", data[:8])
                        body = data[8:-2].decode()
                        answers = [b"a" * 4096, b"b"] if body == "long" else [body.encode()]
                        if kind == 3 and body != "secret":
                            number = -1
                        for answer in answers:
                            stream.write(struct.pack("<iii", len(answer) + 10, number, 0) + answer + b"\0\0")
                        stream.flush()
        threading.Thread(target=serve, daemon=True).start()
        port = listener.getsockname()[1]
        with self.assertRaises(ProbeError):
            Rcon(port, "wrong")
        connection = Rcon(port, "secret")
        self.assertEqual(connection.command("list"), "list")
        self.assertEqual(connection.command("long"), "a" * 4096 + "b")
        connection.close()

    def test_translated_messages(self):
        texts = {"a": "Set %s to %s", "b": "%2$s before %1$s, 100%%", "c": "C"}
        self.assertEqual(server.render({"translate": "a", "with": ["x", {"translate": "c"}]}, texts), "Set x to C")
        self.assertEqual(server.render({"translate": "b", "with": [1, {"text": "t", "extra": ["!"]}]}, texts), "t! before 1, 100%")
        self.assertEqual(server.render({"translate": "unknown.key"}, texts), "unknown.key")

    def test_command_line(self):
        environment = {key: value for key, value in os.environ.items() if not key.startswith("CIRCUIT_")}
        call = lambda *arguments: subprocess.run([sys.executable, TOOL / "probe.py", *arguments], env=environment,
                                                 capture_output=True, text=True)
        self.assertEqual(call("list").returncode, 0)
        self.assertEqual(call("list", "--family", "V30").returncode, 0)
        for wrong in (("list", "no/such"), ("list", "--topic", "nope"), ("list", "--version", "9"), ("detect",)):
            self.assertEqual(call(*wrong).returncode, 1, wrong)
        shown = call("table", "--format", "json", "--recordings", str(self.work))
        self.assertEqual({row["result"] for row in json.loads(shown.stdout)["probes"]} - {"not-run", "not-applicable"}, set())
        self.assertEqual(call("compare", "--recordings", str(self.work)).returncode, 1)


if __name__ == "__main__":
    unittest.main()
