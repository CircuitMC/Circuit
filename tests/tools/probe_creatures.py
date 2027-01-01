# SPDX-License-Identifier: AGPL-3.0-only
"""Dry run the creature scripts, including every generated pack function, without processes or sockets."""
from functools import cache
import json
from pathlib import Path
import re
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from probekit import ProbeError, courses, field, nbt, probes, runner, server, snbt, versions
from probekit.stage import Stage

FIXTURES = Path(__file__).resolve().parents[1] / "fixtures"


@cache
def evidence(version):
    registry = (FIXTURES / f"registries/java-{version}.txt").read_text().splitlines()
    names = {key: set(entries) for line in registry if line.startswith("registry ")
             for _, key, *entries in [line.split()]}
    names["rules"] = next(set(line.split()[1:]) for line in registry if line.startswith("game_rules "))
    names["suggestions"] = {line[2:] for line in (FIXTURES / f"commands/suggestions-{version}.txt").read_text().splitlines()
                            if line.startswith("+ ")}
    names["mobs"] = {row["case"] for row in map(json.loads, (FIXTURES / f"probes/creatures/leads-{version}.jsonl").read_text().splitlines())
                     if "case" in row}
    replies = (FIXTURES / f"commands/sdata-{version}.txt").read_text()
    names["mobs"].update(re.findall(r"^> summon (\w+) ", replies, re.M))
    names["blocks"] = {line.split("[")[0].split()[0] for line in (FIXTURES / f"maps/colors-{version}.txt").read_text().splitlines()
                       if line.startswith("minecraft:")}
    # Air and bubble columns are absent from the map experiment. The older collision report is a delta.
    for path in (FIXTURES / "collision").glob("collision-*.tsv"):
        names["blocks"].update(line.split()[0] for line in path.read_text().splitlines()
                               if line.startswith(("minecraft:air\t", "minecraft:bubble_column\t")))
    return names


@cache
def first_animals():
    return probes.load()["worlds/first_animals"].module().settings(False)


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
                    r"(?:in \S+ )?if loaded (?:-?\d+ ){2}-?\d+|if entity \S+|if data entity \S+ \S+|"
                    r"(?:in \S+ )?if block (?:-?\d+ ){3}\S+|if items entity \S+ weapon.offhand \w+"),
        "setblock": r"(?:-?\d+ ){3}\S+",
        "fill": r"(?:-?\d+ ){6}\S+(?: hollow)?",
        "summon": r"\S+ (?:-?\d+(?:\.\d+)? ){2}-?\d+(?:\.\d+)?(?: \{.*\})?",
        "save-all": r"flush",
    }

    def __init__(self, version):
        self.version = version
        self.names = evidence(str(version))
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
        if root == "forceload" and len(args.split()) == 5:
            x, z, u, w = (int(n) // 16 for n in args.split()[1:])
            assert (abs(x - u) + 1) * (abs(z - w) + 1) <= 256, command
        if root == "summon":
            assert args.split()[0] in self.names["mobs"], command
        if root in ("summon", "setblock") or (root == "data" and args.startswith("merge ")):
            if "{" in command:
                tag = snbt.read(command[command.index("{"):])
                assert isinstance(tag, dict)
                if "sound_variant" in tag:
                    assert tag["sound_variant"] in self.names["minecraft:wolf_sound_variant"], command
        if root in ("fill", "setblock"):
            block = args.split()[6 if root == "fill" else 3]
            assert "minecraft:" + re.split(r"[\[{]", block)[0] in self.names["blocks"], command
        if root == "fillbiome":
            assert "minecraft:" + args.split()[-1] in self.names["minecraft:worldgen/biome"], command
        if root == "damage":
            assert "minecraft:" + args.split()[2] in self.names["minecraft:damage_type"], command
        if root == "scoreboard" and args.startswith("objectives add rest "):
            assert args.split()[-1] in self.names["suggestions"], command
        if root == "gamerule":
            assert args.split()[0] in self.version.names["rule"].values(), command
            assert args.split()[0] in self.names["rules"], command


class DryServer(server.Server):
    kind = "official"

    def __init__(self, version):
        self.version, self.commands, self.now, self.turns = version, Commands(version), 0, 0
        self.cases, self.functions = [], set()
        self.clients = []
        self.started, self.events, self.rate = None, False, 20

    def start(self):
        pass

    def stop(self):
        self.clients.clear()

    def join(self, name, **kwargs):
        def rows():
            if not self.events:
                return [["rx", "statistics", {"entries": [{"categoryId": 0, "statisticId": 0, "value": self.now}]}],
                        ["rx", "respawn", {}]]
            return ([["rx", "system_chat", {"content": field.MARK}]] * self.turns +
                    [["rx", "entity_status", {"entityStatus": 21}], ["rx", "hurt_animation", {"entityId": 1}]] +
                    [["rx", "sound_effect", {"sound": i, "soundCategory": 0, "volume": 1, "pitch": 1}] for i in (1, 2, 3)])
        viewer = SimpleNamespace(name=name, entity=1, rows=rows)
        viewer.quit = viewer.look = viewer.request = viewer.send = viewer.use_on = lambda *_, **kwargs: None
        self.clients.append(viewer)
        return viewer

    def pack(self, name, files):
        for path, content in files.items():
            if ":" in path:
                self.version.name("pack_folder", path.partition(":")[0])
            if "/worldgen/noise_settings/" in path:
                reference = first_animals()
                assert content.keys() == reference.keys()
                assert content["noise_router"].keys() == reference["noise_router"].keys()
            if path.endswith(".mcfunction"):
                self.functions.add(path)
                self.events |= field.MARK in content
                for command in content.splitlines():
                    self.commands.check(command, 2)

    def answers(self, commands, **kwargs):
        for line in commands:
            self.commands.check(line)
            if line.startswith("tick rate "):
                self.rate = int(line.split()[-1])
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
                    tables = {"stat_type": {0: "custom"}, "custom_stat": {0: "time_since_rest"},
                              "sound_event": {1: "entity.creeper.primed", 2: "entity.evoker.prepare_attack",
                                              3: "entity.warden.sonic_charge"}, "entity_type": {1: "item"}}
                    ctx = probes.Context(probe, version, s, s, SimpleNamespace(names=tables.__getitem__))
                    module = probe.module()
                    if hasattr(module, "prepare"):
                        module.prepare(ctx)
                    with patch.object(field, "read_log", s.log), patch.object(Stage, "id", lambda *_: 12):
                        runner.execute(module, ctx)
                    self.assertTrue(s.cases)
                    self.assertLess(s.now / s.rate, probe.data["minutes"] * 60)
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
        known = probes.load()
        for group, count in (("pounces", 20), ("banks", 13), ("strolling", 22)):
            probe = known["creatures/" + group]
            self.assertEqual(len(list(courses.trials(probe.data["cases"]))), count)
            self.assertTrue(probe.revision)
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

    def test_recorded_data(self):
        # The conversations saved components. Render their actual styled SNBT with the
        # same English prefixes that snbt.answer consumes in the older console probes.
        texts = {"commands.data.storage.query": "Storage %s has the following contents: %s",
                 "commands.data.entity.query": "%s has the following entity data: %s"}
        for version in versions.load():
            for scene, source, expected in (("sdata", "entity", 14), ("snbt", "storage", {"a": 1})):
                lines = (FIXTURES / f"commands/{scene}-{version}.txt").read_text().splitlines()
                component = next(line[2:] for line in lines if line.startswith(f'< {{translate:"commands.data.{source}.query"'))
                reply = server.render(snbt.read(component), texts)
                self.assertEqual(field.data(SimpleNamespace(ask=lambda _: [reply]), source), expected)
            rows = (FIXTURES / f"probes/progress/statistics-{version}.jsonl").read_text().splitlines()
            grew = next(row["value"]["grew"] for row in map(json.loads, rows) if row.get("case") == "forty ticks")
            self.assertEqual(grew["custom/time_since_rest"], grew["custom/play_time"])
        with self.assertRaises(ProbeError):
            field.data(SimpleNamespace(ask=lambda _: ["Found no elements matching n"]), "storage field:draw n")

    def test_observation_guards(self):
        s = DryServer(next(iter(versions.load().values())))
        ctx = SimpleNamespace(server=s, reports=SimpleNamespace(names=lambda _: {}))
        with patch.object(field, "read_log", s.log):
            self.assertEqual(field.measure(ctx, 3, until=lambda _: False, stride=2)["triggered"], False)
            self.assertEqual(field.measure(ctx, 3, until=lambda _: True, stride=2)["ticks"], 2)
        player = {"t": s.now, "Tags": ["player", "subject"]}
        for frames, rows in ((2, [player]), (1, [player]), (1, [])):
            with patch.object(field, "read_log", lambda *_: {"t": s.now, "frames": frames, "rows": rows}):
                with self.assertRaises(ProbeError):
                    field.measure(ctx, 1, subject=True)
        with self.assertRaises(ProbeError):
            field.packets(ctx, [], ticks=1)
        self.assertEqual(field.packets(ctx, [["rx", "system_chat", {"content": field.MARK}],
                                             ["rx", "entity_status", {"entityStatus": 21}]], 1),
                         [[1, "entity_status", {"entityStatus": 21}]])
