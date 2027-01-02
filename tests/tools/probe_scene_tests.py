# SPDX-License-Identifier: AGPL-3.0-only
"""Dry runs with the command declarations recorded from the two servers. No jar or socket."""
import json
import math
import os
import re
import struct
import sys
import tempfile
import unittest
import zlib
from functools import cache
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / "tools/probe"))
from probekit import ProbeError, Unsupported, containers, nbt, probes, runner, scene, server, snbt, versions
from probekit.client import Client

COMMANDS = ROOT / "tests/fixtures/commands"
OBSERVATIONS = ROOT / "tests/fixtures/probes"
SCENES = versions.catalogue()["scenes"]


class Tree:
    """Walk the recorded declarations whose branch digests are in tree-*.txt.
    Check literals, redirects, arity, numeric ranges and our subset of arguments.
    Cross-check names and states against Circuit's per-protocol tables.
    A packet does not contain the server's component or SNBT codecs.
    """
    def __init__(self, version):
        path = ROOT / "src/view" / f"command_tree_{str(version).replace('.', '_')}.inc"
        self.nodes = []
        for line in path.read_text().splitlines():
            if not line[:1].isdigit():
                continue
            flags, name, parser, props, suggest, redirect, _, kids = line.split()
            children = []
            if kids != ".":
                for span in kids.split(","):
                    ends = span.split("-")
                    children.extend(range(int(ends[0]), int(ends[-1]) + 1))
            self.nodes.append(SimpleNamespace(flags=int(flags), name=name if name != "." else "",
                               parser=parser, props=props, suggest=suggest, redirect=redirect, children=children))
        self.roots = {self.nodes[i].name: i for i in self.nodes[0].children}
        self.expected = {line.split()[1]: line.split()[2] for line in (COMMANDS / f"tree-{version}.txt").read_text().splitlines()
                         if line.startswith("4 ")}
        self.shift = any(node.parser == "17" and node.name == "color" for node in self.nodes)
        self.saddle = version.can("saddle_slot")
        content = (ROOT / "src/protocol" / f"content_{version.protocol}.cpp").read_text()
        blocks, items, entities = content.split("\n  },\n  {\n", 2)
        self.blocks = {}
        for line in blocks.splitlines():
            if match := re.match(r'    \{"minecraft:(\w+)"', line):
                self.blocks[match[1]] = {key: set(re.findall(r'"(\w+)"', values))
                                         for key, values in re.findall(r'\{"(\w+)", \{([^}]+)\}', line)}
        self.items, self.entities = (set(re.findall(r'"minecraft:(\w+)"', text)) for text in (items, entities))

    def describe(self, i):
        node = self.nodes[i]
        redirect = "-" if node.redirect == "." else self.nodes[int(node.redirect)].name
        parser, props = ("" if part == "." else part for part in (node.parser, node.props))
        suggest = "" if node.suggest == "." else "minecraft:" + node.suggest
        return f"{node.name}|{node.flags}|{parser}|{props}|{suggest}|{redirect}(" + ",".join(map(self.describe, node.children)) + ")"

    @cache
    def verify(self, name):
        if name not in self.expected:
            raise AssertionError(f"unknown command {name}")
        h = 0xcbf29ce484222325
        for byte in self.describe(self.roots[name]).encode():
            h = (h ^ byte) * 0x100000001b3 & ((1 << 64) - 1)
        if f"{h:016x}" != self.expected[name]:
            raise AssertionError(f"tree digest for {name}")

    def block(self, word):
        state, brace, tail = word.partition("{")
        if brace and not isinstance(snbt.read(brace + tail), dict):
            return False
        kind, bracket, props = state.removeprefix("minecraft:").partition("[")
        if kind not in self.blocks:
            return False
        if bracket:
            if not props.endswith("]"):
                return False
            seen = set()
            for pair in props[:-1].split(","):
                key, _, value = pair.partition("=")
                if key in seen or value not in self.blocks[kind].get(key, ()):
                    return False
                seen.add(key)
        return True

    def argument(self, node, words):
        parser = int(node.parser)
        if self.shift and parser > 17:
            parser -= 1
            if parser > 46:
                parser -= 1
        word = words[0]
        if parser in (1, 2, 3):
            if not re.fullmatch(r"-?\d+" if parser == 3 else r"-?\d+(?:\.\d+)?", word):
                return 0
            raw = bytes.fromhex(node.props)
            bounds = iter(struct.unpack(">" + {1: "f", 2: "d", 3: "i"}[parser] * raw[0].bit_count(), raw[1:]))
            if raw[0] & 1 and float(word) < next(bounds) or raw[0] & 2 and float(word) > next(bounds):
                return 0
            return 1
        elif parser == 0:
            return int(word in ("true", "false"))
        elif parser in (8, 9, 10, 11, 27, 28):
            count = {8: 3, 9: 2, 10: 3, 11: 2, 27: 1, 28: 2}[parser]
            pattern = r"-?\d+" if parser in (8, 9) else r"-?\d+(?:\.\d+)?"
            return count if len(words) >= count and all(re.fullmatch(pattern, x) for x in words[:count]) else 0
        elif parser == 6:
            if word.startswith("@"):
                if any(kind not in self.entities for kind in re.findall(r"[\[,]type=!?(?:minecraft:)?(\w+)", word)):
                    return 0
                return int(bool(re.fullmatch(r"@[aesnp](?:\[.+\])?", word)) and
                           (not int(node.props, 16) & 1 or word[1] not in "ae" or "limit=1" in word))
            return int(bool(re.fullmatch(r"[\w-]{1,16}|[a-f0-9-]{36}", word)))
        elif parser in (12, 13):
            return int(self.block(word))
        elif parser == 15 and word == "*":  # only a predicate matches every item
            return 1
        elif parser in (14, 15):
            return int(word.partition("[")[0].removeprefix("minecraft:") in self.items)
        elif parser == 30 and word == "@s":
            return 1
        elif parser in (5, 23, 30):
            return int(bool(re.fullmatch(r"[#\w.-]+", word)))
        elif parser == 21:
            return int(snbt.read(word) is not None)
        elif parser == 22:
            return int(bool(re.fullmatch(r"[\w.]+(?:\[-?\d+\][\w.]*)*", word)))
        elif parser == 24:
            return int(word in ("dummy", "trigger") or bool(re.fullmatch(r"minecraft\.(used|broken|custom):minecraft\.\w+", word)))
        elif parser == 25:
            return int(word == "=")
        elif parser in (33, 34):
            if word == "saddle":
                return int(self.saddle)
            if parser == 34 and word == "container.*":  # only a range names them all
                return 1
            return int(bool(re.fullmatch(r"weapon\.mainhand|armor\.chest|(?:container|hotbar)\.\d+", word)))
        elif parser == 38:
            return int(bool(re.fullmatch(r"-?\d+(?:\.\.(?:-?\d+)?)?|\.\.-?\d+", word)))
        elif parser == 41:
            return int(word in ("creative", "survival", "spectator", "adventure"))
        elif parser == 42:
            return int(bool(re.fullmatch(r"\d+[dst]?", word)))
        elif parser == 20:
            return int(word.startswith("{") and isinstance(snbt.read(word), dict))
        elif parser == 45 and node.name == "entity":
            return int(word.removeprefix("minecraft:") in self.entities)
        elif parser in (43, 44):
            return int(bool(re.fullmatch(r"#?[a-z0-9_./:-]+", word)))
        elif parser in (35, 36, 40, 45, 46):
            return int(bool(re.fullmatch(r"[a-z0-9_./:-]+", word)))
        return 0

    def walk(self, i, words):
        if not words:
            return bool(self.nodes[i].flags & 4)
        if self.nodes[i].redirect != ".":
            i = int(self.nodes[i].redirect)
        if i == 0:
            self.verify(words[0])
        for j in self.nodes[i].children:
            node = self.nodes[j]
            size = int(node.name == words[0]) if node.parser == "." else self.argument(node, words)
            if size and self.walk(j, words[size:]):
                return True
        return False

    @cache
    def check(self, command, improvements=False):
        words = command.split()
        if words[:2] == ["gamerule", "minecartMaxSpeed"] and improvements:
            # Only present with the built-in pack, see command_table.cpp.
            if len(words) == 3 and 1 <= int(words[2]) <= 1000:
                return
        for word in words:
            stack = []
            for char in word:
                if char in "[{":
                    stack.append(char)
                if char in "]}" and (not stack or stack.pop() != {"]": "[", "}": "{"}[char]):
                    raise AssertionError(command)
            if stack:
                raise AssertionError(command)
        if not self.walk(0, words):
            raise AssertionError(f"cannot follow command tree: {command}")
        for verb in ("fill", "clone"):
            if verb in words:
                pos = words.index(verb) + 1
                start = map(int, words[pos:pos + 3])
                end = map(int, words[pos + 3:pos + 6])
                if math.prod(abs(a-b) + 1 for a, b in zip(start, end)) > 32768:
                    raise AssertionError(f"too many blocks: {command}")


class Player(Client):
    def __init__(self, name):
        self.name, self.entity, self.sequence = name, 1, 0

    def request(self, **request):
        if request.get("packet") == "chat_command":
            self.server.check(request["params"]["command"])

    def rows(self):
        if self.server.probe.id == "chunks/light":
            return [["rx", "map_chunk", {"x": 0, "z": 0, "skyLight": ["hex:ff"]}]]
        if self.server.probe.topic in ("experiments", "structloot"):
            first = [["rx", "open_window", {"windowId": 2, "inventoryType": 1}],
                     ["rx", "window_items", {"windowId": 2, "items": [{"itemCount": 0}, {"itemId": 1, "itemCount": 1}]}]]
        else:
            first = []
        return first + [["rx", "spawn_entity", {"objectUUID": who, "entityId": i, "type": 1, "x": 0, "y": -60, "z": 2}]
                for i, who in enumerate(self.server.summoned)]

    def quit(self):
        pass


class Dry(server.Server):
    """Exercise the control flow, not a simulation of any game rule."""
    kind = "official"

    def __init__(self, tree, version, probe):
        self.tree, self.version, self.probe = tree, version, probe
        self.world = ROOT / "tests/fixtures"
        self.clients, self.time = [], 0
        self.summoned = []

    def check(self, line):
        self.tree.check(line, "minecart_improvements" in self.probe.data.get("feature_packs", []))

    def pack(self, name, files):
        for key, value in files.items():
            self.version.name("pack_folder", key.partition(":")[0])
            if key.endswith(".mcfunction"):
                for line in value.splitlines():
                    self.check(line)
            else:
                json.dumps(value, allow_nan=False)

    def join(self, name=server.OPERATOR, **options):
        player = Player(name)
        player.server = self
        self.clients.append(player)
        return player

    def step(self, ticks=1, **options):
        self.check(f"tick step {ticks}")
        self.time += ticks

    def stop(self):
        self.clients.clear()

    def start(self):
        pass

    def game_time(self):
        self.check("time query gametime")
        return self.time

    def answers(self, commands, asking=False):
        return [self.answer(line) for line in commands]

    def answer(self, line):
        self.check(line)
        if line == "kill @e[type=!player]":
            self.summoned.clear()
        if match := re.search(r"UUID:\[I;7,0,0,(\d+)\]", line):
            self.summoned.append(f"00000007-0000-0000-0000-{int(match[1]):012x}")
        if "data get storage stage:log e" in line:
            return ['Storage stage:log has the following contents: [{n: "credit", t: 5, p: "alice"}]']
        if "data get storage" in line:
            return ["Storage x has the following contents: [{state:0,t:0}]"]
        if "data get block" in line:
            return ["Block at 1, 2, 3 has the following block data: {exit_portal:[I;100,80,0]}"]
        if line.endswith("get entity @s"):
            return ["Pig has the following entity data: {Tags:[probe]}"]
        if "data get entity" in line:
            if line.endswith("@e[type=villager,limit=1] UUID") and self.summoned:
                return [f"Villager has the following entity data: [I;7,0,0,{int(self.summoned[-1][-12:], 16)}]"]
            value = {"Pos": "[17.5d, -60.0d, 8.5d]", "UUID": "[I;1,2,3,4]", "Rotation": "[0f, 0f]",
                     "Offers.Recipes": "[{buy:{id:emerald},buyB:{id:book}}]"}.get(line.split()[-1], "1b")
            return [f"alice has the following entity data: {value}"]
        return ["Test passed"]


class Scenes(unittest.TestCase):
    def test_catalogue(self):
        import probe as cli

        known = probes.load()
        guide = (ROOT / "tools/probe/SCENES.md").read_text()
        commands = re.findall(r"^\| .record_scene ([\w/]+).\s*\|[^|]+\| (\d+) \|$", guide, re.MULTILINE)
        self.assertCountEqual([name for name, _ in commands],
                              [f"{topic}/{name}" for topic, names in SCENES.items() for name in names])
        for name, minutes in commands:
            args = cli.parser().parse_args(["run", "--server", "official", name])
            self.assertEqual(args.probes, [name])
            self.assertEqual(known[name].data["minutes"], int(minutes))
        for topic, ids in SCENES.items():
            self.assertCountEqual([f"{topic}/{name}" for name in ids],
                                  [p.id for p in known.values() if p.topic == topic])
            for name in ids:
                probe = known[f"{topic}/{name}"]
                self.assertIn("tick_command", probe.requires)
                for version in versions.load().values():
                    self.assertLessEqual(set(probe.data.get("feature_packs", [])), set(version.feature_packs))
        for name in ("trades", "careers", "dust", "rails"):
            ordinary = known[f"experiments/{name}_control"]
            experiment = known[f"experiments/{name}"]
            self.assertNotIn("feature_packs", ordinary.data)
            self.assertEqual(len(experiment.data["feature_packs"]), 1)
            for key in ("seed", "rules", "world"):
                self.assertEqual(ordinary.data[key], experiment.data[key])

    def test_declarations(self):
        for version in versions.load().values():
            tree = Tree(version)
            for invalid in ("ride alice mount @e", "setblock 0 1 stone", "execute if loaded 0 1 2 run nonsense",
                            "gamerule noSuchRule true", "time set", "tick step -1", "setblock 0 0 0 vault[ominous=on]",
                            "give alice no_item", "summon unknown 0 0 0", "execute if entity @e[type=not_a_mob]"):
                with self.assertRaises(AssertionError, msg=invalid):
                    tree.check(invalid)

    def test_launch_settings(self):
        known = probes.load()
        for version in versions.load().values():
            with tempfile.TemporaryDirectory() as work:
                settings = runner.Settings(work, work, {str(version): "unused"}, circuit="unused", port=25565)
                with self.assertRaises(Unsupported):
                    settings.server("circuit", version, known["experiments/trade_dust"], work)
                for i, (probe, expected) in enumerate((
                    ("experiments/rails", ["builtin-pack=minecart_improvements"]),
                    ("chunks/view", ["view-distance=2", "simulation-distance=4"]),
                    ("travel/closed", ["allow-nether=false"]),
                    ("structloot/maps", ["level-type=minecraft:normal", "generate-structures=true", f"biome-reports={work}"]),
                )):
                    with patch.object(server, "file_hash", return_value="test"), patch.object(server, "language", return_value={}):
                        s = settings.server("circuit", version, known[probe], Path(work) / str(i))
                    variable = version.jar_variable.replace("VANILLA_JAR", "BIOME_REPORTS")
                    with patch.dict(os.environ, {variable: work}), patch.object(s, "launch"):
                        s.start()
                    config = (s.directory / "circuit.properties").read_text().splitlines()
                    self.assertLessEqual(set(expected), set(config))
                    if probe == "structloot/maps":
                        self.assertFalse(any(line.startswith("generator-settings=") for line in config))

    def test_flushed_files(self):
        known = probes.load()
        with tempfile.TemporaryDirectory() as directory:
            world = Path(directory)
            folder = world / "data"
            folder.mkdir()
            s = SimpleNamespace(world=world, kind="official", setup=lambda command: self.assertEqual(command, "save-all flush"))
            (folder / "random_sequences.dat").write_bytes(nbt.packed({"data": {"sequences": {"pair:p0": [1, 2], "other": []}}}))
            self.assertEqual(containers.sequences(s, "pair:"), {"pair:p0": [1, 2]})
            (folder / "map_5.dat").write_bytes(nbt.packed({"data": {"xCenter": 12, "colors": [-1, 0, 1]}}))
            tag, encoded = known["structloot/maps"].module().saved(s)["maps"]["map_5"]
            self.assertEqual(tag, {"xCenter": 12})
            self.assertEqual(zlib.decompress(bytes.fromhex(encoded)), bytes((255, 0, 1)))

    def test_packets(self):
        tables = {"item": {1: "brush", 2: "emerald"}, "menu": {1: "merchant"}, "stat_type": {1: "used"}}
        context = SimpleNamespace(reports=SimpleNamespace(names=tables.__getitem__))
        stack = {"itemId": 1, "itemCount": 2}
        deal = {"inputItem1": {"id": 2, "count": 1}, "inputItem2": None, "outputItem": stack}
        rows = [["rx", "open_window", {"windowId": 2, "inventoryType": 1}],
                ["rx", "window_items", {"items": [None, stack, None, stack], "windowId": 2}],
                ["rx", "trade_list", {"trades": [deal]}],
                ["rx", "statistics", {"entries": [{"categoryId": 1, "statisticId": 1, "value": 4}]}],
                ["rx", "close_window", {"windowId": 2}]]
        self.assertEqual(containers.occupied(rows, 3), [1])
        self.assertEqual(scene.window(rows), 2)
        opened, items, trades, stats, closed = scene.packets(context, rows, scene.WINDOW + ("trade_list", "statistics"))
        self.assertEqual(opened, ["open_window", "merchant", 2])
        self.assertEqual(items[1]["1"], ["brush", 2, []])
        self.assertEqual(trades[1]["trades"][0]["inputItem1"]["id"], "emerald")
        self.assertEqual(stats, ["statistics", [["used", "brush", 4]]])
        self.assertEqual(closed, ["close_window", 2])
        with self.assertRaises(ProbeError):
            scene.packets(context, [["status", "throw", "unknown packet"]], ())

    def test_replies(self):
        # Restore the SNBT from the colored text in actual /data replies.
        def flatten(part):
            return str(part.get("text", part.get("", ""))) + "".join(map(flatten, part.get("extra", [])))
        for version in versions.load().values():
            for name, kind, expected in (("clone", "block", [{"count": 3, "Slot": 0, "id": "minecraft:diamond"}]),
                                         ("sdata", "entity", 14), ("talk_packs", "storage", ["load two", "only one", "only two"])):
                line = next(row for row in (COMMANDS / f"{name}-{version}.txt").read_text().splitlines()
                            if row.startswith(f'< {{translate:"commands.data.{kind}.query"'))
                value = flatten(snbt.read(line[2:])["with"][-1])
                label = "contents" if kind == "storage" else f"{kind} data"
                self.assertEqual(scene.data([f"x has the following {label}: {value}"]), expected)
            progress = (OBSERVATIONS / f"progress/told-{version}.jsonl").read_text().splitlines()
            replies = [json.loads(line)["value"]["holds"]["diamonds"] for line in progress if '"holds": {"diamonds"' in line]
            self.assertEqual({scene.passed([answer]) for answer in replies}, {True, False})
            loot = (OBSERVATIONS / f"loot/kept_data-{version}.jsonl").read_text().splitlines()
            missing = next(row for row in loot if "The target block is not a block entity" in row)
            self.assertIsNone(scene.data(json.loads(missing)["value"]["before"], optional=True))
            box = json.loads(next(row for row in loot if '"shulker box with a table, TNT"' in row))["value"]
            tag = scene.data(["x has the following block data: " + box["before"][0]])
            self.assertEqual(tag["LootTable"], containers.IGLOO)
            self.assertEqual(tag["LootTableSeed"], 5)
            self.assertIn({"loot_table": containers.IGLOO, "seed": 5},
                          [stack.get("components", {}).get("minecraft:container_loot") for stack in box["stacks"]])
        for reply in ([], ["Unknown command<--[HERE]"], ["something else"]):
            with self.assertRaises(ProbeError):
                scene.data(reply, optional=True)
            with self.assertRaises(ProbeError):
                scene.passed(reply)
        with self.assertRaises(ProbeError):
            scene.entities(["unexpected output"])
        self.assertEqual(scene.entities([]), [])

    def test_scenes(self):
        known = probes.load()
        for version in versions.load().values():
            tree = Tree(version)
            for probe in known.values():
                if probe.topic not in SCENES:
                    continue
                if version.missing(probe.requires):
                    continue
                with self.subTest(version=str(version), probe=probe.id):
                    self.assertTrue(0 < probe.data["minutes"] <= 10)
                    s, cases = Dry(tree, version, probe), {}

                    def row(name, status, value=None, **extra):
                        self.assertEqual(status, "observed", extra)
                        self.assertNotIn(name, cases)
                        cases[name] = json.dumps(value, allow_nan=False)

                    reports = SimpleNamespace(names=lambda key: {1: "pig"}, resources=lambda key: ["blocks/stone", "chests/igloo_chest"])
                    context = probes.Context(probe, version, s, SimpleNamespace(row=row), reports)
                    module = probe.module()
                    if hasattr(module, "prepare"):
                        module.prepare(context)
                    runner.execute(module, context)
                    self.assertTrue(cases)


if __name__ == "__main__":
    unittest.main()
