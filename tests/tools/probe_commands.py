# SPDX-License-Identifier: AGPL-3.0-only
"""Dry check of command paths. The fixture has digests, the recorded packet has the nodes.
This accepts the subset of argument forms used by the scenes. The server still has to
interpret the NBT, resolve targets, load pack entries and check world preconditions.
"""
import functools
import json
import re
import struct
from pathlib import Path
from types import SimpleNamespace

from probekit import snbt

ROOT = Path(__file__).resolve().parents[2]


def node(line):
    flags, name, parser, props, suggestions, redirect, _, ranges = line.split()
    children = []
    if ranges != ".":
        for span in ranges.split(","):
            ends = list(map(int, span.split("-")))
            children.extend(range(ends[0], ends[-1] + 1))
    return SimpleNamespace(flags=int(flags), name=name.replace(".", ""), parser=parser.replace(".", ""),
                           props=props.replace(".", ""), children=children,
                           suggestions="" if suggestions == "." else "minecraft:" + suggestions,
                           redirect=None if redirect == "." else int(redirect))


def words(command):
    """Keep quoted text, selectors, block states and SNBT together."""
    stack, quote, start = [], None, 0
    for i, c in enumerate(command + " "):
        if quote:
            if c == quote and command[i - 1] != "\\":
                quote = None
        elif c in "'\"":
            quote = c
        elif c in "[{":
            stack.append(c)
        elif c in "]}":
            if not stack or stack.pop() != {"]": "[", "}": "{"}[c]:
                raise AssertionError(command)
        elif c == " " and not stack:
            if start != i:
                yield command[start:i]
            start = i + 1
    if stack or quote:
        raise AssertionError(command)


@functools.cache
def states(version):
    # The light fixtures share all unchanged states. The supplement replaces the old
    # property space for the heart. Block names are checked separately per version.
    directory = ROOT / "tests/fixtures/light"
    result = {}
    shared, = (p for p in directory.glob("states-*.tsv") if not p.name.endswith("-only.tsv"))
    for path in (shared, directory / f"states-{version}-only.tsv"):
        if not path.exists():
            continue
        entries = {}
        for line in path.read_text().splitlines():
            if line.startswith("minecraft:"):
                name, _, props = line.split("\t")[0].removeprefix("minecraft:").partition("[")
                if props:
                    entries.setdefault(name, []).append(frozenset(props[:-1].split(",")))
        result.update(entries)
    return result


class Commands:
    def __init__(self, version):
        path = ROOT / "src/view" / f"command_tree_{str(version).replace('.', '_')}.inc"
        self.nodes = [node(line) for line in path.read_text().splitlines() if line and line[0].isdigit()]
        self.roots = {self.nodes[i].name: i for i in self.nodes[0].children}
        fixture = ROOT / f"tests/fixtures/commands/tree-{version}.txt"
        self.hashes = dict(line.split()[1:] for line in fixture.read_text().splitlines() if line.startswith("4 "))
        tables = json.loads((ROOT / f"compatibility/inventory/java-{version}.json").read_text())["kinds"]
        self.names = {k: set(v.get("names", [])) for k, v in tables.items()}
        self.states = states(str(version))
        suggestions = ROOT / f"tests/fixtures/commands/suggestions-{version}.txt"
        self.suggestions = {line.split()[1] for line in suggestions.read_text().splitlines() if line.startswith("+ minecraft:")}
        registry = ROOT / f"tests/fixtures/registries/{version.manifest}.txt"
        self.variants = {row[1]: row[2:] for line in registry.read_text().splitlines()
                         if line.startswith("registry ") and (row := line.split())[1].endswith("_variant")}
        self.checked = set()

    def describe(self, i):
        n = self.nodes[i]
        target = "-" if n.redirect is None else self.nodes[n.redirect].name
        return "|".join((n.name, str(n.flags), n.parser, n.props, n.suggestions, target)) + "(" + \
            ",".join(map(self.describe, n.children)) + ")"

    def check_root(self, name):
        if name not in self.checked:
            h = 0xcbf29ce484222325
            for c in self.describe(self.roots[name]).encode():
                h = ((h ^ c) * 0x100000001b3) & 0xffffffffffffffff
            if f"{h:016x}" != self.hashes[name]:
                raise AssertionError(f"command packet differs from the fixture for {name}")
            self.checked.add(name)

    def argument(self, n, args):
        p, word = int(n.parser), args[0]
        if p == 0:
            return int(word in ("true", "false"))
        if p in (1, 2, 3):
            raw = bytes.fromhex(n.props)
            lower, upper = -float("inf"), float("inf")
            fmt = {1: "f", 2: "d", 3: "i"}[p]
            if raw[0] & 1:
                lower = struct.unpack_from(">" + fmt, raw, 1)[0]
            if raw[0] & 2:
                upper = struct.unpack_from(">" + fmt, raw, len(raw) - struct.calcsize(fmt))[0]
            try:
                return int(lower <= (int(word) if p == 3 else float(word)) <= upper)
            except ValueError:
                return 0
        if p in (8, 9, 10, 11) or n.name in ("rot", "rotation"):
            width = 3 if p in (8, 10) else 2
            pattern = r"[~^](?:-?\d+(?:\.\d*)?)?|-?\d+" + ("" if p in (8, 9) else r"(?:\.\d*)?")
            places = args[:width]
            if len(places) != width or len({a.startswith("^") for a in places}) != 1:
                return 0
            return width if all(re.fullmatch(pattern, a) for a in places) else 0
        if p in (5, 7):
            return int(bool(re.fullmatch(r"[a-zA-Z0-9_.+-]+", word)))
        if p == 6:
            if word.startswith("@"):
                if not re.fullmatch(r"@[aenprs](?:\[.+\])?", word):
                    return 0
                opts = word[3:-1].split(",") if len(word) > 2 else []
                for option in opts:
                    if option.startswith("type="):
                        self.resource("entity", option[5:].removeprefix("!"))
                    elif not re.fullmatch(r"(?:name|tag)=!?\w+|limit=1|sort=nearest|distance=\.\.\d+", option):
                        return 0
                return int(not (int(n.props, 16) & 1 and word[1] in "ae" and "limit=1" not in opts))
            return int(bool(re.fullmatch(r"[\w-]+", word)))
        if p in (12, 13, 14, 15):
            name = re.split(r"[\[{]", word)[0]
            self.resource("block" if p < 14 else "item", name)
            if p < 14 and word[len(name):].startswith("["):
                props = word[len(name)+1:word.index("]")].split(",")
                if (len({part.partition("=")[0] for part in props}) != len(props)
                        or not any(set(props) <= s for s in self.states.get(name.removeprefix("minecraft:"), []))):
                    raise AssertionError(f"unrecorded state {word}")
            if p < 14 and "{" in word:
                snbt.read(word[word.index("{"):])
            if p >= 14 and word != name:
                match = re.fullmatch(r"\[([a-z_/]+)=(.+)\]", word[len(name):])
                if not match or "minecraft:" + match[1] not in self.suggestions:
                    return 0
                key, value = match[1], snbt.read(match[2])
                if key == "ominous_bottle_amplifier":
                    return int(isinstance(value, int) and 0 <= value <= 4)
                return int(value in self.variants["minecraft:" + key.replace("/", "_")])
        elif n.name in ("nbt", "value"):
            snbt.read(word)
        elif n.name in ("targetPath", "sourcePath", "path"):
            return int(bool(re.fullmatch(r"\w+(?:\[-1\])?(?:\.\w+)*", word)))
        elif n.name in ("time", "duration"):
            return int(word.isdecimal() and int.from_bytes(bytes.fromhex(n.props), "big") <= int(word) < 2**31)
        elif n.name == "dimension":
            return int(word in ("overworld", "the_nether", "the_end"))
        elif n.name == "slot":
            return int(word in ("weapon.mainhand", "armor.head", "armor.chest"))
        elif n.name in ("name", "message") and p < 20:
            return int(isinstance(json.loads(word), str))
        elif n.name in ("id", "target", "source", "name"):
            return int(bool(re.fullmatch(r"[a-z0-9_.-]+:[a-z0-9_./-]+", word)))
        elif n.name in ("structure", "feature"):
            return int(word in self.suggestions)
        elif n.name in ("entity", "effect", "damageType", "attribute", "biome") and p >= 43:
            self.resource("damage_type" if n.name == "damageType" else n.name, word)
        elif n.name == "gamemode":
            return int(word in ("creative", "survival", "spectator", "adventure"))
        else:
            raise AssertionError(f"unchecked argument {n.name} ({p})")
        return 1

    def resource(self, kind, name):
        if name.removeprefix("minecraft:") not in self.names[kind]:
            raise AssertionError(f"unknown {kind} {name}")

    def check(self, command):
        def walk(i, args):
            if not args:
                return self.nodes[i].flags & 4
            if self.nodes[i].redirect is not None:
                i = self.nodes[i].redirect
            if i == 0:
                self.check_root(args[0])
            nodes = self.nodes[i].children
            for child in nodes:
                n = self.nodes[child]
                if not n.parser and args[0] == n.name:
                    return walk(child, args[1:])
            for child in nodes:
                n = self.nodes[child]
                if n.parser and (length := self.argument(n, args)) and walk(child, args[length:]):
                    return True
            return False
        try:
            if not walk(0, list(words(command.lstrip("?")))):
                raise AssertionError("no executable path")
        except (AssertionError, IndexError, KeyError, ValueError) as error:
            raise AssertionError(f"{command} ({error})") from error


def dry(probe, version, tree, frame=None, answers=None, spawns=()):
    """Run both hooks, including every generated pack command, without starting any process."""
    from unittest.mock import patch
    from probekit import encounter, runner, server

    class Client:
        entity = 11
        sequence = 0

        def __init__(self, name):
            self.name, self.marks = name, 0

        def rows(self):
            count, self.marks = self.marks, 0
            return [("rx", "system_chat", {"content": encounter.MARK})] * count + [
                ("rx", "spawn_entity", {"entityId": i + 1, "type": i, "objectUUID": "00000001-0000-0002-0000-000300000004"}) for i in range(len(spawns))
            ] + [("rx", "explosion", {}), ("rx", "statistics", {"entries": []})]

        def request(self, op):
            assert op == "settle"

        def send(self, packet, **params):
            if packet == "chat_command":
                tree.check(params["command"])

        def __getattr__(self, key):
            if key not in ("use", "use_on", "look", "sneak", "quit"):
                raise AttributeError(key)
            return lambda *args, **kw: None

    class Server:
        world = ROOT / "tests/fixtures/anvil" / str(version)
        kind = "official"
        rules = server.Server.rules
        freeze = server.Server.freeze
        ticks = 0
        clock = 0
        clients = {}
        active = False

        def pack(self, name, files):
            for path, contents in files.items():
                if path.endswith(".mcfunction"):
                    self.setup(*contents.splitlines())

        def setup(self, *commands):
            for command in commands:
                tree.check(command)
                if command.endswith("watch:log on set value 1b"):
                    self.active = True
                if command == "data remove storage watch:log on":
                    self.active = False

        def step(self, ticks=1):
            self.setup(f"tick step {ticks}", "time query gametime")
            self.clock += ticks
            if self.active:
                self.ticks = ticks
                for client in self.clients.values():
                    client.marks += ticks

        def sprint(self, ticks):
            self.setup(f"tick sprint {ticks}")
            self.ticks = self.clock = ticks

        def ask(self, command):
            self.setup(command)
            if answers and (value := answers(command)) is not None:
                return value
            if "data get block " in command:
                return ["Block has the following block data: {Items: []}"]
            if command.endswith(" UUID"):
                return ["alice has the following entity data: [I; 1, 2, 3, 4]"]
            if command.startswith("execute "):
                return ["Test passed"]
            raise AssertionError(f"no dry answer for {command}")

        def answers(self, commands, asking=False):
            return [self.ask(command) for command in commands]

        def load(self, x, z, x2, z2):
            self.setup(f"forceload add {x} {z} {x2} {z2}", f"execute if loaded {x} 0 {z}")

        def join(self, name):
            self.clients[name] = Client(name)
            return self.clients[name]

        def start(self):
            self.clients.clear()

        def stop(self):
            self.setup("stop")

    machine, cases = Server(), []
    machine.version = version

    def frames(self, count=None):
        ticks, machine.ticks = machine.ticks, 0
        tree.check("save-all flush")
        tree.check("data get storage watch:log frames")
        if callable(frame):
            return [dict(frame(t, ticks), time=machine.clock - ticks + t) for t in range(ticks + 1)]
        return [dict(frame or {}, time=machine.clock - ticks + t) for t in range(ticks + 1)]

    def case(name, observe, requires=()):
        if not version.missing(requires):
            assert name not in cases, name
            cases.append(name)
            json.dumps(observe(), allow_nan=False)

    reports = SimpleNamespace(names=lambda name: dict(enumerate(spawns)), states=lambda: {})
    context = SimpleNamespace(server=machine, probe=probe, version=version, case=case, data=probe.data, reports=reports)
    module = probe.module()
    with patch.object(encounter.Watch, "frames", frames):
        module.prepare(context)
        runner.execute(module, context)
    return cases
