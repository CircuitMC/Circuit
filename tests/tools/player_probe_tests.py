# SPDX-License-Identifier: AGPL-3.0-only
"""Drive the player probes without sockets. Check commands against the recorded declarations.

tree-*.txt has the permission roots and sub-tree digests. The nodes themselves are the
recorded command packets in src/view. Walk their literals, argument widths and redirects.
This catches a misplaced keyword or a missing argument. Registry lookup, SNBT codecs and
effects of commands still need a server.
"""
import json
import re
import sys
import tempfile
import unittest
from unittest.mock import patch
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / "tools/probe"))
from probekit import ProbeError, listing, rcon, probes, runner, scene, server, versions

SCENES = (
    "join/registries", "join/required",
    "admin/protection", "admin/listing", "admin/console", "admin/remote",
    "cmdblocks/placement", "cmdblocks/joints", "cmdblocks/chain", "cmdblocks/carts",
    "admin/admission",
    "join/returns", "join/latency", "admin/idle",
    "chat/teams", "chat/locator", "chat/notices",
    "seen/events", "seen/updates", "seen/targets", "seen/timers",
    "seen/tracking", "seen/voices",
    "commands/traces", "commands/create", "commands/tests",
    "commands/merges", "commands/slots", "commands/shadow", "commands/draw_control", "commands/draw_uniform", "commands/draw_chance",
    "worlds/packs",
    "worlds/sky", "worlds/spectators", "worlds/border",
    "worlds/beds", "worlds/sleep",
    "menus/handwork", "menus/workshops", "menus/interrupted", "progress/pickup",
)


def words(line):
    stack, word, quoted, escaped = [], "", "", False
    for c in line + " ":
        if escaped:
            escaped = False
        elif quoted:
            if c == quoted:
                quoted = ""
            elif c == "\\":
                escaped = True
        elif c in ("'", '"'):
            quoted = c
        elif c in "{[":
            stack.append(c)
        elif c in "]}":
            assert stack.pop() == {"]": "[", "}": "{"}[c], line
        elif c == " " and not stack:
            if word:
                yield word
            word = ""
            continue
        word += c
    assert not quoted and not stack, line


class Tree:
    def __init__(self, version):
        roots = ROOT / f"tests/fixtures/commands/tree-{version}.txt"
        self.allowed = {(int(level), name) for line in roots.read_text().splitlines() if not line.startswith("#")
                        for level, name, _ in [line.split()]}
        path = ROOT / ("src/view/command_tree_" + str(version).replace(".", "_") + ".inc")
        self.nodes = [line.split() for line in path.read_text().splitlines() if line[:1].isdigit()]
        self.message = next(parser for _, name, parser, *_ in self.nodes if name == "action" and parser in ("19", "20"))
        self.checked = set()

    def accepts(self, line, level=4):
        if (line, level) in self.checked:
            return True
        tokens = list(words(line))

        def walk(parent, at):
            if at == len(tokens):
                return int(self.nodes[parent][0]) & 4
            redirect = self.nodes[parent][5]
            if redirect != ".":
                parent = int(redirect)
            if not parent and (level, tokens[at]) not in self.allowed:
                return False
            for group in self.nodes[parent][7].split(","):
                if group == ".":
                    continue
                bounds = group.split("-")
                for i in range(int(bounds[0]), int(bounds[-1]) + 1):
                    _, name, parser, properties, _, _, required, _ = self.nodes[i]
                    if required != "." and int(required) > level:
                        continue
                    size = 1
                    if parser == ".":
                        if name != tokens[at]:
                            continue
                    elif parser == "0":
                        if tokens[at] not in ("true", "false"):
                            continue
                    elif parser == "3" and not re.fullmatch(r"-?\d+", tokens[at]):
                        continue
                    elif parser == self.message or (parser == "5" and properties == "02"):
                        size = len(tokens) - at
                    elif parser in ("8", "9", "10", "11", str(int(self.message) + 9)):
                        size = 3 if parser in ("8", "10") else 2
                        if not all(re.fullmatch(r"[~^]?(?:-?\d+(?:\.\d*)?|-?\.\d+)?", value)
                                   for value in tokens[at:at + size]):
                            continue
                    if at + size <= len(tokens) and walk(i, at + size):
                        return True
            return False

        if tokens and walk(0, 0):
            self.checked.add((line, level))
            return True
        return False


class Client:
    def __init__(self, host, name):
        self.server, self.name = host, name
        self.entity, self.sequence = 7, 0
        self.process = self
        self.held = False

    def release(self):
        self.held = False

    def admitted(self):
        return True

    def wait(self, timeout):
        return 0

    def timeline(self, packets):
        return [[10, "rx", "keep_alive", {}], [20, "tx", "select_known_packs", self.selection],
                [30, "rx", "configuration:add_resource_pack", {}]]

    def rows(self):
        return [["rx", "spawn_entity", {"entityId": i + 1, "type": i}] for i in range(4)] + [
                ["rx", "window_items", {"windowId": 1, "stateId": 7, "items": []}],
                ["rx", "open_window", {"windowId": 1, "inventoryType": 0}],
                ["rx", "statistics", {"entries": []}],
                ["rx", "recipe_book_add", {"entries": [{"recipe": {"displayId": 200}}]}]]

    def request(self, **request):
        if request["op"] == "raw":
            packet = bytes.fromhex(request["hex"])[0]
            assert packet in self.server.version.names["play_input"].values()

    def send(self, packet, **params):
        if packet == "chat_command":
            # The two direct permission probes deliberately include a hidden or incomplete root.
            if params["command"] not in ("test", "test stop"):
                self.server.ask(params["command"], self.server.settings.get("operators", {}).get(self.name, 4))

    def quit(self):
        self.server.clients.remove(self)

    batch = server.Client.batch
    click = server.Client.click
    close = server.Client.close
    use = server.Client.use
    use_on = server.Client.use_on
    look = server.Client.look


class Console:
    kind = "official"
    rules = server.Server.rules

    def __init__(self, version, tree, work):
        self.version, self.tree, self.directory = version, tree, work
        self.world = work / "world"
        self.clients = []
        self.process, self.lines = self, []
        self.port, self.rcon_port = 25565, 25575
        self.settings = {}
        self.ticks = 0

    def join(self, name="ProbeOp", **options):
        client = Client(self, name)
        client.held = options.get("hold", False)
        client.selection = options.get("selection", b"").hex()
        self.clients.append(client)
        return client

    def ask(self, command, level=4):
        assert self.tree.accepts(command, level), (self.version.version, level, command)
        return ["Test passed"]

    def answers(self, commands, **options):
        return [self.ask(command) for command in commands]

    command = ask
    raw = ask

    def setup(self, *commands):
        self.answers(line.lstrip("?") for line in commands)

    def pack(self, name, files):
        for path, text in files.items():
            if path.endswith(".mcfunction"):
                for line in text.splitlines():
                    if line and line != "nope" and not line.startswith(("#", "$")):
                        self.ask(line, self.settings.get("properties", {}).get("function-permission-level", 2))
        server.write_pack(self.world / "datapacks" / name, name, self.version, files)

    def load(self, *coords):
        self.ask("forceload add " + " ".join(map(str, coords)))

    def game_time(self):
        return self.ticks

    def _reach(self, goal, timeout):
        self.ticks = goal

    def freeze(self):
        self.ask("tick freeze")

    def step(self, ticks=1):
        self.ask(f"tick step {ticks}")
        self.ticks += ticks

    def rcon(self):
        return self

    def fragments(self, line):
        self.ask(line)
        return [b"ok"]

    def close(self):
        pass

    def wait(self, timeout):
        return 0

    def reload(self):
        self.ask("reload")

    def start(self):
        pass

    def stop(self):
        self.clients.clear()

    def sprint(self, ticks, timeout=600):
        self.ask(f"tick sprint {ticks}")
        self.ticks += ticks

    def names(self, registry):
        if registry == "entity_type":
            return dict(enumerate(("sheep", "villager", "wandering_trader", "cow")))
        return {0: "speed" if registry == "mob_effect" else "chest"}


class Dry(unittest.TestCase):
    def test_passive_log_does_not_send_or_consume_a_marker(self):
        with tempfile.TemporaryDirectory() as tmp:
            client = server.Client.__new__(server.Client)
            client.record = Path(tmp) / "log"
            client.at = 0
            rows = [[55, "rx", "configuration:disconnect", {"reason": "full"}],
                    [56, "rx", "system_chat", {"text": "probe-mark-1-end"}],
                    [57, "status", "end", "closed"]]
            client.record.write_text("".join(json.dumps(row) + "\n" for row in rows) + "[58,")
            self.assertEqual(client.timeline({"disconnect", "system_chat"}), [rows[0], rows[2]])
            self.assertEqual(client.at, 0)

    def test_inputs_match_packet_tables(self):
        for v in versions.load().values():
            packets = (ROOT / f"src/protocol/packets_{v.protocol}.cpp").read_text()
            for name, number in v.names["configuration_input"].items():
                self.assertIn(f'configuration, Bound::serverbound, {number:#04x}, "{name}"', packets)
            for name, number in v.names["play_input"].items():
                if number is None:
                    self.assertFalse(v.can("dialogs"))
                    continue
                self.assertIn(f'play, Bound::serverbound, {number:#04x}, "{name}"', packets)
        self.assertEqual(scene.varint(200), b"\xc8\x01")

    def test_split_multibyte_reply(self):
        connection = rcon.Rcon.__new__(rcon.Rcon)
        connection._send = lambda kind, body: 2 if body == "list" else 1
        text = ("a" * 4095 + "石").encode()
        frames = iter(((1, text[:4096]), (1, text[4096:]), (2, b"players")))
        connection._frame = lambda: next(frames)
        self.assertEqual(b"".join(connection.fragments("query")), text)

    def test_display(self):
        display = probes.load()["menus/handwork"].module().display
        self.assertEqual(display([["recipe_book_add", {"entries": [{"recipe": {"displayId": 300}}]}]]), 300)
        self.assertIsNone(display([]))
        with self.assertRaises(ProbeError):
            display([["recipe_book_add", {"entries": [{"recipe": {"other": 1}}]}]])

    def test_commands(self):
        definitions = probes.load()
        for version in versions.load().values():
            tree = Tree(version)
            self.assertFalse(tree.accepts("execute if block 1 2 stone"))
            self.assertFalse(tree.accepts("tick freeze", 2))
            for name in SCENES:
                probe = definitions[name]
                with self.subTest(version=str(version), scene=name), tempfile.TemporaryDirectory() as tmp:
                    self.assertLessEqual(probe.data["minutes"], 10)
                    if version.missing(probe.requires):
                        continue
                    host = Console(version, tree, Path(tmp))
                    host.settings.update(probe.data.get("world", {}))
                    self.seen = set()
                    context = probes.Context(probe, version, host, self, host)
                    module = probe.module()
                    if hasattr(module, "prepare"):
                        module.prepare(context)
                    with patch.object(listing, "status", return_value="00"), patch.object(listing, "query", return_value=[]), \
                            patch.object(rcon, "Rcon", side_effect=ProbeError("refused")):
                        # remote imports the connection class when the script is loaded.
                        if name == "admin/remote":
                            module = probe.module()
                        runner.execute(module, context)
                    self.assertTrue(self.seen)

    def row(self, name, status, value=None, sample=0, reason=None):
        self.assertIn(status, ("observed", "not-applicable"), reason)
        self.assertNotIn((name, sample), self.seen)
        self.seen.add((name, sample))
        json.dumps(value, sort_keys=True)


if __name__ == "__main__":
    unittest.main()
