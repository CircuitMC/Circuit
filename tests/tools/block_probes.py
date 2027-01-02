# SPDX-License-Identifier: AGPL-3.0-only
"""Dry runs only. Walk the recorded command declarations and exercise the observation code."""
from functools import lru_cache
import json
from pathlib import Path
import re
import struct
import unittest
from unittest.mock import patch

from probekit import ProbeError, clicking, probes, runner, snbt, versions
from probekit.client import Client
from probekit.server import Server
from topics.survival import books, decor, scene

ROOT = Path(__file__).resolve().parents[2]
FIXTURES = ROOT / "tests/fixtures"


def block_properties(version):
    """Check block states with the local registry. The command packet only gives their argument type."""
    text = (ROOT / "src/gameplay/block_registry_data.cpp").read_text()

    def table(name):
        return text.split(" " + name + "[] = {", 1)[1].split("};", 1)[0]

    allowed = re.findall(r'"(.*?)"', table("values"))
    properties = [(key, allowed[int(start):int(start) + int(count)]) for key, start, count in
                  re.findall(r'\{"(.*?)", (\d+), (\d+)\}', table("properties"))]
    blocks = [(name, dict(properties[int(start):int(start) + int(count)])) for name, start, count in
              re.findall(r'\{"(.*?)", (\d+), (\d+),', table("blocks"))]
    active = re.findall(r"\{\d+, (\d+)\}", table("blocks_" + str(version).replace(".", "_")))
    return dict(blocks[int(i)] for i in active)


class Commands:
    """The declaration packet, checked against command_level_cases.cpp's level-four digests.
    Verify paths, arity, numeric bounds, literals and block properties. The full
    argument codecs still belong to the server.
    """
    def __init__(self, version):
        path = ROOT / "src/view" / f"command_tree_{str(version).replace('.', '_')}.inc"
        self.blocks = block_properties(version)
        self.items = set(re.findall(r'"minecraft:(.*?)"', (ROOT / "src/gameplay/item_registry.cpp").read_text()))
        self.nodes = []
        for line in path.read_text().splitlines():
            if not line[:1].isdigit():
                continue
            flags, name, parser, props, suggestion, redirect, _, spans = line.split()
            children = []
            for span in spans.split(",") if spans != "." else []:
                start, _, end = span.partition("-")
                children.extend(range(int(start), int(end or start) + 1))
            self.nodes.append((int(flags), name.strip("."), parser, props, suggestion, redirect, children))
        expected = dict(line.split()[1:] for line in (FIXTURES / f"commands/tree-{version}.txt").read_text().splitlines()
                        if line.startswith("4 "))
        for i in self.nodes[0][-1]:
            name = self.nodes[i][1]
            digest = 0xcbf29ce484222325
            for byte in self.describe(i).encode():
                digest = (digest ^ byte) * 0x100000001b3 % (1 << 64)
            if f"{digest:016x}" != expected[name]:
                raise AssertionError(f"{version} declaration mismatch for {name}")

    def describe(self, i):
        flags, name, parser, props, suggestion, redirect, children = self.nodes[i]
        target = "-" if redirect == "." else self.nodes[int(redirect)][1]
        hint = "minecraft:" + suggestion if flags & 16 else ""
        head = "|".join((name, str(flags), parser.strip("."), props.strip("."), hint, target))
        return head + "(" + ",".join(self.describe(child) for child in children) + ")"

    def argument(self, parser, props, name, words):
        word = words[0]
        if parser in ("8", "9", "10", "11") or name in ("rot", "rotation") and parser in ("28", "29"):
            count = 3 if parser in ("8", "10") else 2
            if len(words) < count or not all(re.fullmatch(r"~?-?(?:\d+\.?\d*|\.\d+)", w) for w in words[:count]):
                return 0
            if parser in ("8", "9") and any("." in w for w in words[:count]):
                return 0
            return count
        if parser == "0":
            return int(word in ("true", "false"))
        if parser in ("1", "2", "3"):
            fmt = {"1": ">f", "2": ">d", "3": ">i"}[parser]
            try:
                n = int(word) if parser == "3" else float(word)
            except ValueError:
                return 0
            data = bytes.fromhex(props)
            bounds = [v for v, in struct.iter_unpack(fmt, data[1:])]
            return int((not data[0] & 1 or n >= bounds[0]) and (not data[0] & 2 or n <= bounds[-1]))
        if parser == "6":
            return int(bool(re.fullmatch(r"@[aesp](?:\[.*\])?|[a-zA-Z_][a-zA-Z_0-9]*", word)))
        if name == "gamemode":
            return int(word in ("survival", "spectator", "creative", "adventure"))
        if name == "nbt" or name in ("predicate", "value") and word.startswith("{"):
            return int(isinstance(snbt.read(word), dict))
        if parser in ("12", "13"):
            match = re.fullmatch(r"(?:minecraft:)?([a-z_]+)(?:\[([^]]+)\])?(\{.*\})?", word)
            if not match or match[1] not in self.blocks:
                return 0
            if match[2]:
                for pair in match[2].split(","):
                    key, _, value = pair.partition("=")
                    if value not in self.blocks[match[1]].get(key, ()):
                        return 0
            return int(not match[3] or isinstance(snbt.read(match[3]), dict))
        if parser in ("14", "15"):
            match = re.fullmatch(r"(?:minecraft:)?([a-z_]+)(?:\[(.*)\])?", word)
            return int(bool(match and (match[1] in self.items or match[1] == "air")))
        return 1

    @lru_cache(maxsize=16000)
    def check(self, command):
        def walk(i, words):
            flags, _, _, _, _, redirect, children = self.nodes[i]
            if not words:
                return bool(flags & 4)
            if redirect != ".":
                children = self.nodes[int(redirect)][-1]
            for child in children:
                _, name, parser, props, *_ = self.nodes[child]
                if parser == "." and words[0] == name:
                    return walk(child, words[1:])
            for child in children:
                _, name, parser, props, *_ = self.nodes[child]
                if parser != ".":
                    width = self.argument(parser, props, name, words)
                    if width and walk(child, words[width:]):
                        return True
            return False
        try:
            ok = walk(0, command.split())
        except (IndexError, ValueError):
            ok = False
        if not ok:
            raise AssertionError(f"no executable path for {command}")


class Player(Client):
    def __init__(self, server, name):
        self.name, self.server = name, server
        self.entity, self.sequence, self.at = 1, 0, server.now

    def request(self, **options):
        if options.get("packet") == "block_place" and options["params"]["hand"] == 1:
            self.opened = True
        if options.get("packet") == "chat_command":
            self.server.tree.check(options["params"]["command"])

    def rows(self):
        count, self.at = self.server.now - self.at, self.server.now
        if getattr(self, "opened", False):
            self.opened = False
            return [["rx", "open_window", {"windowId": 7}]]
        if self.server.born:
            self.server.born = False
            return [["rx", "spawn_entity", dict(entityId=12, type=0, x=0, y=0, z=0)]]
        if self.server.frames:
            return [["rx", "system_chat", {"content": "lab.tick"}]] * count
        if getattr(self, "chunks", False):
            return [["rx", "map_chunk", dict(x=0, z=0, blockEntities=[])]]
        return [["rx", "block_change", {"location": dict(x=x, y=y, z=z), "type": 0}]
                for x, y, z in ((0, 0, 0), (8, -40, 8))]


class DryServer(Server):
    """Feed synthetic answers through the real scripts, pack generation and setup checks."""
    def __init__(self, version, tree):
        self.version, self.tree, self.now = version, tree, 0
        self.kind, self.frames, self.born = "official", False, False

    def stop(self):
        self.tree.check("stop")

    def start(self):
        self.now += 2

    def names(self, registry):
        return dict(enumerate(("wooden_axe", "diamond_axe", "honeycomb")))

    def states(self):
        return dict(enumerate(["stone", *self.tree.blocks]))

    def join(self, name, **options):
        player = Player(self, name)
        player.chunks = bool(options.get("want"))
        return player

    def pack(self, name, files):
        for path, content in files.items():
            if path.endswith(".mcfunction"):
                for command in content.splitlines():
                    self.tree.check(command)

    def game_time(self):
        return self.now

    def _reach(self, goal, timeout):
        self.now = goal

    def step(self, ticks=1):
        self.tree.check(f"tick step {ticks}")
        self.now += ticks

    def answers(self, commands, asking=False):
        return [self.reply(command) for command in commands]

    def reply(self, command):
        self.tree.check(command)
        if command.startswith("summon "):
            self.born = True
        if command.startswith("scoreboard players get"):
            return ["alice has 1 [done]"]
        if command.startswith("forceload remove 480") or (
                command.startswith("forceload remove 496") and not self.border):
            self.removed = "512"
        if command.startswith("forceload remove -16"):
            self.removed = "8"
        if command.startswith("forceload add"):
            self.removed = None
        if command.startswith("execute if loaded") and command.split()[3] == getattr(self, "removed", None):
            return ["Test failed"]
        if command == "tick unfreeze":
            self.start_time, self.frames = self.now, True
        if command.startswith("execute ") and " if " in command and " run " not in command:
            return ["Test passed"]
        if "run data get entity @s Item" in command:
            return ['Stick has the following entity data: {id:"minecraft:stick",count:1}']
        if command.startswith("data get storage lab:dig"):
            index = int(command.split("[")[1][:-1])
            return [f"Storage lab:dig has the following contents: {{time:{self.start_time + index}}}"]
        if command.startswith("data get entity @e[type=painting"):
            return ['Painting has the following entity data: {variant:"minecraft:kebab"}']
        if command.startswith("data get entity"):
            return ["alice has the following entity data: " + ("[]" if command.endswith(" Inventory") else "20s")]
        if "data get block" in command:
            return ["Block has the following block data: {Items:[]}"]
        if command.startswith("data get storage"):
            return ["Storage lab:draw has the following contents: 734"]
        return []


class SurvivalProbes(unittest.TestCase):
    def test_commands(self):
        for index, version in enumerate(versions.load().values()):
            tree = Commands(version)
            for bad in ("tick rate", "setblock 1 2 stone", "execute if block 1 2 3 air run bogus", "tick rate -5",
                        "setblock 0 0 0 wheat[age=8]", "setblock 0 0 0 cobweb[powered=true]", "setblock 0 0 0 nothing",
                        "item replace entity alice weapon.mainhand with bogus", "data merge block 1 2 3 {count:1"):
                with self.assertRaises(AssertionError):
                    tree.check(bad)
            known = probes.load()
            mine = versions.catalogue()["capabilities"]["tick_command"]["probes"]
            self.assertLessEqual(set(mine), set(known))
            for probe in known.values():
                if probe.id not in mine:   # survival_probes.py runs the other scenes of this topic
                    continue
                with self.subTest(version=str(version), probe=probe.id):
                    self.assertTrue(probe.revision)
                    server = DryServer(version, tree)
                    server.border = index % 2  # Exercise both unload paths across the two dry runs.
                    context = probes.Context(probe, version, server, None, server)
                    self.assertIsNone(version.missing(probe.requires))
                    self.assertLessEqual(probe.data["minutes"], 10)
                    rows = {}

                    def case(name, function, requires=(), sample=0):
                        self.assertNotIn((name, sample), rows)
                        result = function()
                        self.assertIsNotNone(result)
                        rows[name, sample] = json.dumps(result, allow_nan=False)
                    context.case = case
                    module = probe.module()
                    if hasattr(module, "prepare"):
                        module.prepare(context)
                    with patch("time.sleep"):   # nothing happens here that a scene could wait for
                        runner.execute(module, context)
                    self.assertTrue(rows)
                    if probe.id == "survival/copper":
                        self.assertIn(("wooden_axe on copper_door: carried", 0), rows)
                        self.assertTrue(all("copper" in name for name, _ in rows))

    def test_copper(self):
        known = probes.load()
        original, repeat = (known[key].data for key in ("blocks/clicking_items", "survival/copper"))
        blocks = block_properties(next(iter(versions.load())))
        items = {"wooden_axe", "diamond_axe", "honeycomb"}

        def settings(data):
            return [(name, clicking.scene_of(data["defaults"], state, case))
                    for name, state, _, case in clicking.cases_of(data, set(blocks), items) if "copper" in state]

        self.assertEqual(settings(original), settings(repeat))

    def test_answers(self):
        for version in versions.load():
            root = FIXTURES / "probes"
            events = (root / f"progress/event_facts-{version}.jsonl").read_text().splitlines()
            breed = next(json.loads(line)["value"] for line in events if '"breed cow, fed by alice and alice"' in line)
            self.assertTrue(scene.test(breed["count"]))
            self.assertFalse(scene.test(breed["eggs"]))
            loot = (root / f"loot/kept_data-{version}.jsonl").read_text().splitlines()
            furnace = next(json.loads(line)["value"] for line in loot if '"furnace with things, hand"' in line)
            own = scene.value(["Block has the following block data: " + furnace["before"][0]])
            self.assertEqual(own["Items"][0]["id"], "minecraft:cod")
            told = (root / f"progress/told-{version}.jsonl").read_text().splitlines()
            holds = next(json.loads(line)["value"]["holds"] for line in told if '"the second criterion"' in line)
            self.assertTrue(scene.test([holds["diamonds"]]))
            self.assertEqual(books.score([holds["score"]]), 1)
            clicks = (FIXTURES / "clicks/clicks.txt").read_text().splitlines()
            stack = next(line.split("\t")[11] for line in clicks if version in line.split("\t")[0]
                         and "\thand on potted_acacia_sapling\t" in line)
            self.assertEqual(scene.value(["alice has the following entity data: " + stack])[0]["Slot"], 0)
            # The command fixture records translated chat. The console supplies the English wrapper.
            queries = (FIXTURES / f"commands/snbt-{version}.txt").read_text().splitlines()
            chat = snbt.read(queries[queries.index("> data get storage t:x v") + 1][2:])
            self.assertEqual(chat["translate"], "commands.data.storage.query")
            payload = "".join(part.get("text", part.get("")) for part in chat["with"][1]["extra"])
            self.assertEqual(scene.value(["Storage t:x has the following contents: " + payload]), {"a": 1})
        for read in (scene.test, scene.value, books.score):
            for bad in ([], ["no answer"], ["Unknown command<--[HERE]"]):
                with self.assertRaises(ProbeError):
                    read(bad)

    def test_head_packets(self):
        tag = {"type": "compound", "value": {"profile": {"type": "string", "value": "Scene"}}}
        chunk = {"x": 0, "z": 0, "blockEntities": [tag], "chunkData": "ignored"}
        rows = [["rx", "map_chunk", chunk | {"x": 1}], ["rx", "map_chunk", chunk],
                ["rx", "tile_entity_data", {"nbtData": tag}]]
        self.assertEqual(decor.head_packets(rows), [["map_chunk", [{"profile": "Scene"}]],
                                                    ["tile_entity_data", {"nbtData": {"profile": "Scene"}}]])
