# SPDX-License-Identifier: AGPL-3.0-only
"""Dry run the creature scripts, including every generated pack function, without processes or sockets."""
import json
from pathlib import Path
import re
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from probekit import ProbeError, courses, field, nbt, probes, runner, server, snbt, versions
from probekit.stage import Stage

FIXTURES = Path(__file__).resolve().parents[1] / "fixtures"


class Commands:
    """tree-* gives permission, root and a digest. Check the argument forms used here separately."""
    forms = {
        "tellraw": r'@a "field-turn"',
        "difficulty": r"peaceful|easy|normal|hard",
        "gamemode": r"(?:survival|spectator|creative) \w+",
        "tp": r"\S+ (?:-?[\d.]+ ){2}-?[\d.]+(?: -?[\d.]+ -?[\d.]+)?",
        "effect": r"clear \S+|give \S+ \w+ (?:infinite|\d+) \d+ true",
        "attribute": r"\S+ \w+ base set [\d.]+",
        "spawnpoint": r"\S+ -?\d+ -?\d+ -?\d+",
        "item": r"replace entity \S+ [\w.]+ with \S+(?: \d+)?",
        "damage": r"\S+ [\d.]+ \w+(?: by \S+)?",
        "clear": r"\w+",
        "random": r"reset (?:\*|[\w:/]+) \d+ false false|value 1\.\.1000000000 [\w:/]+",
        "weather": r"clear|thunder",
        "scoreboard": r"objectives add \w+ [\w:.]+|players get \w+ \w+|players (?:set|add) #turn field [01]",
        "fillbiome": r"(?:-?\d+ ){6}\w+",
        "ride": r"\S+ mount \S+",
        "rotate": r"alice (?:facing entity \S+ eyes|90 0)",
        "tick": r"freeze|(?:step|rate|sprint) \d+",
        "time": r"set (?:midnight|day|night|noon|\d+)|query (?:gametime|daytime)",
        "gamerule": r"\w+ (?:true|false|\d+)",
        "kill": r"\S+",
        "forceload": r"add -?\d+ -?\d+(?: -?\d+ -?\d+)?|remove (?:all|-?\d+ -?\d+(?: -?\d+ -?\d+)?)",
        "function": r"[a-z_]+:[a-z_/0-9]+",
        "tag": r"\S+ (?:add|remove) \w+",
        "data": (r"get (?:storage|entity) \S+(?: \S+)?|remove storage \S+ \S+|"
                 r"merge (?:block (?:-?\d+ ){3}|entity \S+ )\{.*\}|modify storage \S+ \S+ (?:set|append) (?:value .+|from block (?:-?\d+ ){3}\S+|from (?:entity|storage) \S+(?: \S+)?)"),
        "execute": (r"(?:(?:as|at|in) \S+ |on (?:target|vehicle) |(?:if|unless) (?:entity \S+|data storage \S+ \S+) |"
                    r"(?:if|unless) (?:biome|block) ~ ~(?:-1)? ~ \S+ |if block (?:-?\d+ ){3}\S+ |"
                    r"if predicate \S+ |if dimension \S+ |if loaded (?:-?\d+ ){3}|"
                    r"store result storage \S+ \S+ int 1 )+run .+|store success storage \S+ \S+ byte 1 if predicate \S+|"
                    r"(?:in \S+ )?if loaded (?:-?\d+ ){2}-?\d+|if entity \S+|if data entity \S+ \S+|if block (?:-?\d+ ){3}\S+|if items entity \S+ weapon.offhand \w+"),
        "setblock": r"(?:-?\d+ ){3}\S+",
        "fill": r"(?:-?\d+ ){6}\S+(?: hollow)?",
        "summon": r"\S+ (?:-?\d+(?:\.\d+)? ){2}-?\d+(?:\.\d+)?(?: \{.*\})?",
        "save-all": r"flush",
    }

    def __init__(self, version):
        self.version = version
        self.roots = {(int(level), root) for line in (FIXTURES / f"commands/tree-{version}.txt").read_text().splitlines()
                      if not line.startswith("#") for level, root, digest in [line.split()]}
        self.seen = set()

    def check(self, command, level=4):
        if (command, level) in self.seen:
            return
        self.seen.add((command, level))
        root, _, args = command.partition(" ")
        if (level, root) not in self.roots or not re.fullmatch(self.forms[root], args):
            raise AssertionError(f"{self.version} level {level}: {command}")
        if root == "execute" and " run " in args:
            self.check(args.partition(" run ")[2], level)
        if root in ("fill", "fillbiome"):
            x, y, z, u, v, w = map(int, args.split()[:6])
            assert (abs(u - x) + 1) * (abs(v - y) + 1) * (abs(w - z) + 1) <= 32768, command
        if root == "summon" and " {" in command:
            assert isinstance(snbt.read(command[command.index(" {") + 1:]), dict)
        if root == "gamerule":
            assert args.split()[0] in self.version.names["rule"].values(), command


class DryServer(server.Server):
    kind = "official"

    def __init__(self, version):
        self.version, self.commands, self.now, self.turns = version, Commands(version), 0, 0
        self.cases, self.functions = [], set()
        self.clients = []
        self.started, self.events = None, False

    def start(self):
        pass

    def stop(self):
        self.clients.clear()

    def join(self, name, **kwargs):
        def rows():
            if not self.events:
                return []
            return ([["rx", "system_chat", {"content": field.MARK}]] * self.turns +
                    [["rx", "entity_status", {"entityStatus": 21}], ["rx", "hurt_animation", {"entityId": 1}],
                     ["rx", "sound_effect", {"sound": 1, "soundCategory": 0, "volume": 1, "pitch": 1}]])
        viewer = SimpleNamespace(name=name, entity=1, rows=rows)
        viewer.quit = viewer.look = viewer.request = viewer.send = viewer.use_on = lambda *_, **kwargs: None
        self.clients.append(viewer)
        return viewer

    def pack(self, name, files):
        for path, content in files.items():
            if path.endswith(".mcfunction"):
                self.functions.add(path)
                self.events |= field.MARK in content
                for command in content.splitlines():
                    self.commands.check(command, 2)

    def answers(self, commands, **kwargs):
        for line in commands:
            self.commands.check(line)
            if line.startswith("data modify storage field:log running"):
                self.started = self.now
            if line == "data remove storage field:log running":
                self.turns = self.now - self.started
        return [["Test failed" if line == "execute if entity @e[type=!player]" else "Test passed"] for line in commands]

    def ask(self, line):
        self.commands.check(line)
        if line == "data get storage field:draw n":
            return ["Storage field:draw has the following contents: 1234"]
        if line.startswith("data get entity "):
            return ["bob has the following entity data: [I;1,2,3,4]"]
        if line.startswith("execute if loaded "):
            return ["Test failed"]
        return self.answers([line])[0]

    def step(self, ticks=1):
        self.commands.check(f"tick step {ticks}")
        self.now += ticks
        self.turns = ticks

    def game_time(self):
        self.commands.check("time query gametime")
        return self.now

    def log(self, server, saved):
        self.commands.check("save-all flush" if saved else "data get storage field:log")
        return {"t": self.now, "frames": self.turns, "rows": [{"Tags": [role], "t": self.now, "Pos": [9, 1, 9 + 48 * i],
                                         "Motion": [0, 0, 0], "UUID": [0, 0, 0, i]} for role in ("subject", "mate") for i in range(8)]}

    def row(self, name, status, value=None, **kwargs):
        assert status == "observed", (name, kwargs)
        assert name not in self.cases
        self.cases.append(name)
        json.dumps(value)


class CreatureTopics(unittest.TestCase):
    def test_scenes(self):
        known = probes.load()
        for name in versions.catalogue()["creature_trials"]:
            probe = known[name]
            self.assertTrue(0 < probe.data["minutes"] <= 10)
            for version in versions.load().values():
                with self.subTest(name=name, version=version):
                    s = DryServer(version)
                    s.world = FIXTURES / "anvil" / str(version)
                    ctx = probes.Context(probe, version, s, s, SimpleNamespace(names=lambda key: {1: "creeper.primed evoker.prepare_attack warden.sonic_charge"}))
                    module = probe.module()
                    if hasattr(module, "prepare"):
                        module.prepare(ctx)
                    with patch.object(field, "read_log", s.log), patch.object(Stage, "id", lambda *_: 12):
                        runner.execute(module, ctx)
                    self.assertTrue(s.cases)
                    for command, _ in s.commands.seen:
                        if command.startswith("function "):
                            self.assertIn(command.replace(" ", ":").replace("field:", "field/") + ".mcfunction", s.functions)

    def test_saved_streams_and_sound_variants(self):
        for version in versions.load().values():
            registries = (FIXTURES / f"registries/java-{version}.txt").read_text()
            self.assertEqual("registry minecraft:wolf_sound_variant " in registries, version.can("wolf_voices"))
            world = FIXTURES / "anvil" / str(version)
            self.assertEqual(len(nbt.read(world / version.path("random_sequences"))["data"]["sequences"]["ev:seq"]["source"]), 2)
            path = world / version.path("command_storage").format(namespace="ev")
            self.assertIn("one", nbt.read(path)["data"]["contents"])

    def test_navigation(self):
        for group, count in (("pounces", 20), ("banks", 13), ("strolling", 22)):
            self.assertEqual(len(list(courses.trials(group))), count)
        base = {"Motion": [0, 0, 0], "Pos": [9, 1, 9], "t": 0}
        rows = [dict(base, Tags=["subject"]), dict(base, Tags=["mate"]), dict(base, Age=-24000, t=62)]
        self.assertEqual(courses.courses(rows, 1)[0]["born"][0][:2], [62, [1, 1, 1]])
        with self.assertRaises(ProbeError):
            courses.courses(rows, 2)

    def test_recorded_conditions(self):
        for version in versions.load():
            path = FIXTURES / f"probes/progress/event_facts-{version}.jsonl"
            value = next(r["value"] for r in map(json.loads, path.read_text().splitlines())
                         if r.get("case") == "breed cow, fed by alice and alice")
            for key, expected in (("count", True), ("eggs", False)):
                self.assertEqual(field.passed(SimpleNamespace(ask=lambda cmd: value[key]), "entity @e"), expected)
        with self.assertRaises(ProbeError):
            field.passed(SimpleNamespace(ask=lambda cmd: []), "entity @e")
