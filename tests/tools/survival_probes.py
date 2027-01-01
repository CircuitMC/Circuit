# SPDX-License-Identifier: AGPL-3.0-only
"""Dry runs of the survival scenes. No process, jar, network or registry report is needed."""
"""Dry runs only. Walk the recorded command declarations and exercise the observation code."""
from functools import lru_cache
import json
from pathlib import Path
import re
import struct
from types import SimpleNamespace
import unittest

from probekit import ProbeError, client, probes, runner, server, snbt, survival, versions

ROOT = Path(__file__).resolve().parents[2]
COMMANDS = ROOT / "tests/fixtures/commands"


class Declaration:
    """The packet rows of command_table.cpp, pinned to the level-four hashes of command_level_cases.cpp.

    Walk literals, redirects and argument widths. Check numeric limits and SNBT. The packet
    cannot describe the registry or the codecs inside a component, predicate or selector.
    """
    def __init__(self, version):
        suffix = str(version).replace(".", "_")
        self.new = version.protocol == 772
        self.nodes = []
        for line in (ROOT / f"src/view/command_tree_{suffix}.inc").read_text().splitlines():
            if not line or not line[0].isdigit():
                continue
            flags, name, parser, properties, suggest, link, level, spans = [s if s != "." else "" for s in line.split()]
            children = []
            for span in spans.split(",") if spans else ():
                first, _, last = span.partition("-")
                children.extend(range(int(first), int(last or first) + 1))
            self.nodes.append((int(flags), name, parser, properties, suggest, int(link) if link else None, children))
        self.roots = {self.nodes[i][1]: i for i in self.nodes[0][-1]}
        self.expected = {(int(level), name): digest for line in (COMMANDS / f"tree-{version}.txt").read_text().splitlines()
                         if line and line[0].isdigit() for level, name, digest in [line.split()]}
        self.checked = set()
        suggestions = (COMMANDS / f"suggestions-{version}.txt").read_text()
        self.custom = set(re.findall(r"^\+ (minecraft.custom:minecraft.\w+)$", suggestions, re.M))
        self.components = set(re.findall(r"^\+ minecraft:(\w+)=$", suggestions, re.M))

    def item(self, word):
        name, start, rest = word.partition("[")
        if not re.fullmatch(r"(minecraft:)?[a-z_0-9]+", name):
            return False
        if not start:
            return True
        found = set()
        while rest:
            match = re.match(r"(!?)(?:minecraft:)?(\w+)", rest)
            if not match or match[2] not in self.components or match[2] in found:
                return False
            found.add(match[2])
            rest = rest[match.end():]
            if not match[1]:
                if not rest.startswith("="):
                    return False
                # Find the component boundary with the same nested SNBT reader as data get.
                _, end = snbt._value(rest, 1)
                rest = rest[end:]
            if rest == "]":
                return True
            if not rest.startswith(","):
                return False
            rest = rest[1:]
        return False

    def describe(self, index):
        flags, name, parser, prop, suggest, link, children = self.nodes[index]
        fields = [name, str(flags), parser, prop, "minecraft:" + suggest if suggest else "",
                  "-" if link is None else self.nodes[link][1]]
        return "|".join(fields) + "(" + ",".join(map(self.describe, children)) + ")"

    def width(self, node, words):
        _, name, parser, prop, *rest = self.nodes[node]
        word = words[0]
        if not parser:
            return int(name == word)
        kind = int(parser)
        if self.new and kind > 16:
            kind -= 1
        if kind in (8, 9, 10, 11, 28):
            width = 3 if kind in (8, 10) else 2
            pattern = r"-?\d+" if kind in (8, 9) else r"-?(?:\d+\.?\d*|\.\d+)"
            return width if all(re.fullmatch(pattern, x) for x in words[:width]) else 0
        if kind == 0:
            return int(word in ("true", "false"))
        if kind in (1, 2, 3):
            if not re.fullmatch(r"-?\d+" if kind == 3 else r"-?\d+(?:\.\d+)?", word):
                return 0
            limits = bytes.fromhex(prop)
            fmt = {1: ">f", 2: ">d", 3: ">i"}[kind]
            values = iter(struct.iter_unpack(fmt, limits[1:]))
            if limits[0] & 1 and float(word) < next(values)[0]:
                return 0
            if limits[0] & 2 and float(word) > next(values)[0]:
                return 0
        if kind == 42:
            return int(word.isdigit() and int(word) >= int(prop, 16))
        if kind == 6 and word.startswith("@"):
            if word.startswith(("@a", "@e")) and int(prop, 16) & 1 and "limit=1" not in word:
                return 0
            match = re.fullmatch(r"@[sae](?:\[(.+)\])?", word)
            if not match:
                return 0
            if match[1]:
                for term in match[1].split(","):
                    key, _, value = term.partition("=")
                    if not value or key not in ("name", "type", "distance", "gamemode", "limit", "nbt"):
                        return 0
                    if key == "nbt":
                        snbt.read(value.removeprefix("!"))
        if kind == 24 and word.startswith("minecraft.custom:") and word not in self.custom:
            return 0
        if kind in (14, 15):
            return int(self.item(word))
        if kind == 33:
            return int(bool(re.fullmatch(r"weapon\.(mainhand|offhand)|armor\.(head|chest|legs|feet|body)|"
                                         r"(container|hotbar)\.\d+", word)) or self.new and word == "saddle")
        if kind in (20, 21):
            snbt.read(word)
        if kind in (12, 13) and "{" in word and "[" not in word.partition("{")[0]:
            snbt.read(word[word.index("{"):])
        if kind == 41 and word not in ("survival", "creative", "spectator", "adventure"):
            return 0
        return 1

    def check(self, command, level=4):
        if (command, level) in self.checked:
            return
        words = command.split()
        root = words[0]
        if (level, root) not in self.expected:
            raise AssertionError(f"missing root at level {level}: {command}")
        if level == 2 and self.expected[2, root] != self.expected[4, root]:
            raise AssertionError(f"need a permission-specific tree for {command}")
        if root in self.roots:
            h = 0xcbf29ce484222325
            for byte in self.describe(self.roots.pop(root)).encode():
                h = ((h ^ byte) * 0x100000001b3) & ((1 << 64) - 1)
            if f"{h:016x}" != self.expected[4, root]:
                raise AssertionError(f"tree differs from recording: {root}")

        def visit(index, remaining):
            flags, _, _, _, _, link, children = self.nodes[index]
            if not remaining:
                return flags & 4
            if link is not None:
                if link == 0:
                    self.check(" ".join(remaining), level)
                    return True
                return visit(link, remaining)
            for child in children:
                size = self.width(child, remaining)
                if 0 < size <= len(remaining) and visit(child, remaining[size:]):
                    return True
            return False
        if not visit(0, words):
            raise AssertionError(command)
        self.checked.add((command, level))


class Player(client.Client):
    def __init__(self, host, name):
        self.server, self.name, self.entity, self.sequence = host, name, len(host.clients) + 1, 0
        self.pending = []
        self.record = SimpleNamespace(read_text=lambda: '[1,"rx","kick_disconnect",{"reason":"test"}]')

    def request(self, **request):
        json.dumps(request)
        if request["op"] == "send" and request["packet"] == "chat_command":
            self.server.tree.check(request["params"]["command"])
        if request["op"] == "send" and request["packet"] == "block_place":
            self.pending.append(["rx", "open_window", {"windowId": 1}])
        return {}

    def rows(self):
        result, self.pending = self.pending, []
        return result

    def quit(self):
        self.server.clients.remove(self)


class Dry(server.Server):
    """Exercise the real scripts, including loops and generated pack files, with deterministic inputs."""
    def __init__(self, version, tree):
        self.version, self.tree, self.clients, self.now = version, tree, [], 0
        self.settings = {}
        self.hover_turns = 0

    def start(self):
        pass

    def stop(self):
        for player in list(self.clients):
            player.quit()

    def join(self, name, **options):
        player = Player(self, name)
        self.clients.append(player)
        return player

    def pack(self, name, files):
        json.dumps(files)
        for path, content in files.items():
            if path.endswith(".mcfunction"):
                for line in content.splitlines():
                    self.tree.check(line, 2)

    def names(self, kind):
        return {1: "sheep", 2: "cow"}
import unittest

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
            return int(bool(match and match[1] in self.items))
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
        self.kind, self.frames = "official", False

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

    def game_time(self):
        self.tree.check("time query gametime")
        return self.now

    def answers(self, commands, **options):
        self.now += 1
    def answers(self, commands, asking=False):
        return [self.reply(command) for command in commands]

    def reply(self, command):
        self.tree.check(command)
        if command == "execute if entity @a[name=gap3]":
            self.hover_turns += 1
            if self.hover_turns > 80:
                return ["Test failed"]
        if command == "time query gametime":
            return [f"The time is {self.now}"]
        if command.startswith("say "):
            for player in self.clients:
                player.pending.append(["rx", "system_chat", {"content": command[4:]}])
        if command.startswith(("summon sheep", "summon cow")):
            for player in self.clients:
                player.pending.append(["rx", "spawn_entity", {"entityId": 10, "type": 1 if "sheep" in command else 2}])
        if command.startswith("scoreboard players get"):
            return [f"alice has {self.now} [{command.split()[-1]}]"]
        if command == "data get storage draw:log turns":
            return ["Found no elements matching turns"]
        if command == "data get storage stage:log e":
            return ["Storage stage:log has the following contents: [{n:killed,p:alice,t:1}]"]
        if command == "data get storage fight:log hits":
            return ["Storage fight:log has the following contents: [{turn:4}]"]
        if command == "data get storage fight:log":
            return ["Storage fight:log has the following contents: {first:{Health:1f}}"]
        if command.startswith("data get storage landing:log"):
            index = int(command.split("[")[1][:-1])
            return [f"Storage landing:log has the following contents: {{turn:{index},Health:10f,foodLevel:0,"
                    "foodExhaustionLevel:0f,foodSaturationLevel:0f,foodTickTimer:0}"]
        if command.startswith("execute ") and "run data get entity" in command:
            if "type=trident" in command:
                return ["Trident has the following entity data: {Motion:[0d,0d,-1d],inGround:1b}"]
            return ["Arrow has the following entity data: {Motion:[0d,0d,3d]}"]
        if command.startswith("data get entity "):
            key = command.split()[-1]
            if key in ("equipment", "active_effects", "TicksFrozen", "SpawnX", "SpawnY", "SpawnZ", "respawn", "SleepingX", "sleeping_pos"):
                return [f"Found no elements matching {key}"]
            inventory = [{"Slot": i, "id": "minecraft:stone"} for i in range(36 if self.topic == "survival/drinking" else 1)]
            if self.topic == "survival/belongings":
                inventory[0].update(id="minecraft:filled_map", components={"minecraft:map_id": 0})
            fields = {"Inventory": json.dumps(inventory), "Health": "0f", "Pos": "[0d,-60d,0d]",
                      "Dimension": '"minecraft:the_end"'}
            return [f"alice has the following entity data: {fields.get(key, '0')}"]
        return ["Test passed"]


class Survival(unittest.TestCase):
    def test_scenes(self):
        for version in versions.load().values():
            tree = Declaration(version)
            for probe in probes.load().values():
                if probe.topic != "survival" or version.missing(probe.requires):
                    continue
                with self.subTest(version=str(version), topic=probe.id):
                    host, rows = Dry(version, tree), {}
                    host.topic = probe.id

                    class Writer:
                        def row(self, name, status, value=None, reason=None, sample=0):
                            if status not in ("observed", "not-applicable") or (name, sample) in rows:
                                raise AssertionError((name, status, reason))
                            json.dumps(value, allow_nan=False)
                            rows[name, sample] = status, value

                    context = probes.Context(probe, version, host, Writer(), host)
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
            self.assertEqual(versions.catalogue()["capabilities"]["tick_command"]["probes"],
                             sorted(key for key in known if key.startswith("survival/")))
            for probe in known.values():
                if probe.topic != "survival":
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
                    runner.execute(module, context)
                    self.assertTrue(rows)
                    self.assertLessEqual(probe.data["minutes"], 10)
                    self.assertTrue(module.__doc__)
                    if probe.id == "survival/shooting":
                        for hand in (0, 1):
                            for draw in (24, 25, 26, 40):
                                _, row = rows[f"hand {hand} release after {draw}", 0]
                                inputs = [turn["sent"][0] for turn in row["turns"] if turn["sent"]]
                                self.assertEqual([p[0] for p in inputs], ["use_item", "block_dig"] * 2)
                                self.assertEqual(inputs[0][1]["hand"], hand)
                                self.assertEqual(row["turns"][draw + 1]["sent"], [survival.dig()])
                    if probe.id == "survival/hover":
                        _, row = rows["gap 5", 0]
                        self.assertEqual(row["disconnect"], [["kick_disconnect", {"reason": "test"}]])
                        self.assertEqual([t["online"] for t in row["turns"][78:82]], [True, True, False, False])
                    if probe.id == "survival/bolts":
                        status, _ = rows["bow tipped_arrow scale 2 target True", 0]
                        self.assertEqual(status == "observed", version.can("potion_duration_scale"))
                    if probe.id == "survival/recovery":
                        for _, row in rows.values():
                            self.assertEqual([t["turn"] for t in row["landing and next turns"]], list(range(101)))

    def test_slots_and_packets(self):
        for version in versions.load().values():
            packets = (ROOT / f"src/protocol/packets_{version.protocol}.cpp").read_text()
            for key, code in version.names["packet_hex"].items():
                self.assertIn(f'Bound::serverbound, 0x{code}, "{key}"', packets)
            host = Dry(version, Declaration(version))
            host.topic = "survival/shooting"
            trial = survival.Trial(probes.Context(probes.load()[host.topic], version, host, None, host), "alice")
            snapshots = [trial.data("alice", ("Inventory",)), trial.course([[]], ("Inventory",))["turns"][0]]
            for sample in snapshots:
                self.assertIn("Inventory", sample)
                self.assertEqual("equipment" in sample, version.can("equipment_field"))
                self.assertIsNone(sample.get("equipment"))

    def test_boundaries(self):
        version = next(iter(versions.load().values()))
        host = Dry(version, Declaration(version))
        trial = survival.Trial(probes.Context(probes.load()["survival/movement"], version, host, None, host), "watch")
        watch = trial.players["watch"]
        watch.pending = [["rx", "spawn_entity", {"type": 2}], ["rx", "system_chat", {"content": "[Server] trial-0-end"}],
                         ["rx", "entity_velocity", {"x": 2}], ["rx", "system_chat", {"content": "[Server] trial-1-end"}],
                         ["rx", "entity_destroy", {}]]
        result = trial.timeline([{}, {}])
        self.assertEqual(result["turns"][0]["watch"], [["spawn_entity", {"type": "cow"}]])
        self.assertEqual(result["turns"][1]["watch"], [["entity_velocity", {"x": 2}]])
        self.assertEqual(result["later"]["watch"], [["entity_destroy", {}]])
        with self.assertRaises(ProbeError):
            trial.timeline([{}])

    def test_invalid(self):
        for version in versions.load().values():
            tree = Declaration(version)
            for command in ("tick step -1", "data get entity @e[type=cow] Health",
                            "give alice trident[misspelled=1]", "execute if loaded 1 2",
                            "execute as @a run item replace entity alice not_a_slot with stone"):
                with self.assertRaises(AssertionError, msg=command):
                    tree.check(command)

    def test_answers(self):
        for version, description in versions.load().items():
            def first(source, key, contains=""):
                lines = (COMMANDS / f"{source}-{version}.txt").read_text().splitlines()
                message = next(line[2:] for line in lines if line.startswith("< ") and contains in line
                               and f'commands.data.{key}.query' in line)
                return server.render(snbt.read(message)["with"][-1], {})
            # The component trees include the punctuation, quotes and numeric suffixes.
            inventory = first("talk_modify", "entity")
            result = survival.value(["alice has the following entity data: " + inventory, "alice fell from a high place"])
            self.assertEqual(result[0]["id"], "minecraft:stick")
            self.assertEqual(survival.value(["Storage t:x has the following contents: " + first("snbt", "storage")]), {"a": 1})
            passengers = first("ride", "entity", "AbsorptionAmount")
            packet = "Chicken has the following entity data: {Passengers:" + passengers + "}"
            rows = survival.Trial.records([packet, packet], ["Passengers"])
            self.assertEqual(len(rows), 2)
            for rider in rows[0]["Passengers"]:
                self.assertIn(description.name("player_field", "fall_distance"), rider)
                self.assertEqual(len(rider["Motion"]), 3)
            owner = first("adm", "entity", "minecraft:trident")
            self.assertEqual(survival.value(["Trident has the following entity data: " + owner]), [1, 2, 3, 4])
            equipment = survival.value(["Zombie has the following entity data: " + first("irep", "entity")])
            sword = equipment["mainhand"] if isinstance(equipment, dict) else equipment[0]
            self.assertEqual(sword["id"], "minecraft:diamond_sword")
            damage = (COMMANDS / f"damage-{version}.txt").read_text()
            health = int(damage.split("> data get entity @s Health\n= 1 ", 1)[1].splitlines()[0])
            self.assertEqual(survival.value(["alice has the following entity data: " + first("damage", "entity")]), health)
            rows = [json.loads(line) for line in (ROOT / f"tests/fixtures/probes/progress/told-{version}.jsonl").read_text().splitlines()]
            held = next(row["value"]["holds"] for row in rows if row.get("case") == "the second criterion")
            self.assertEqual(survival.score([held["score"]]), 1)
            self.assertTrue(survival.passed([held["diamonds"]]))
            self.assertFalse(survival.passed([held["lying"]]))
        for answer in ([], ["bad<--[HERE]"], ["Unsupported query"]):
            for parse in (survival.score, survival.passed, lambda lines: survival.value(lines, optional=True)):
                with self.assertRaises(ProbeError):
                    parse(answer)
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
