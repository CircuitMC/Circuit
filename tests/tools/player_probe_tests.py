# SPDX-License-Identifier: AGPL-3.0-only
"""Drive the player probes without sockets. Check commands against the recorded declarations.

tree-*.txt has the permission roots and sub-tree digests. The nodes themselves are the
recorded command packets in src/view. Walk their literals, argument widths and redirects.
This catches a misplaced keyword or a missing argument. Some registry names can be checked locally. Codecs and
effects of commands still need a server.
"""
import copy
import gzip
import json
import re
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[2]
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / "tools/probe"))
import probe as cli
from probekit import ProbeError, listing, nbt, probes, rcon, runner, server, views, versions

SCENES = [name for group in versions.catalogue()["player_scenes"].values() for name in group]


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
        self.allowed = {(int(level), name): digest for line in roots.read_text().splitlines() if not line.startswith("#")
                        for level, name, digest in [line.split()]}
        path = ROOT / ("src/view/command_tree_" + str(version).replace(".", "_") + ".inc")
        self.nodes = [line.split() for line in path.read_text().splitlines() if line[:1].isdigit()]
        self.message = next(parser for _, name, parser, *_ in self.nodes if name == "action" and parser in ("19", "20"))
        data = ROOT / f"compatibility/inventory/java-{version}.json"
        self.names = {key: set(values["names"]) for key, values in json.loads(data.read_text())["kinds"].items()
                      if key in ("block", "item", "entity", "damage_type", "effect", "attribute", "enchantment")}
        self.names["item"].add("air")
        self.checked = set()

    def children(self, parent, level):
        for group in self.nodes[parent][7].split(","):
            if group == ".":
                continue
            bounds = group.split("-")
            for i in range(int(bounds[0]), int(bounds[-1]) + 1):
                required = self.nodes[i][6]
                if required == "." or int(required) <= level:
                    yield i

    def digest(self, root, level):
        # Same serialization as command_level_cases.cpp, including suggestion namespace
        # and the redirect target's name. Never follow redirects while hashing.
        def describe(index):
            flags, name, parser, properties, suggestion, redirect, _, _ = self.nodes[index]
            fields = [name, flags, parser, properties, suggestion, redirect]
            if suggestion != ".":
                fields[4] = "minecraft:" + suggestion
            fields[5] = "-" if redirect == "." else self.nodes[int(redirect)][1]
            header = "|".join("" if field == "." else field for field in fields)
            return header + "(" + ",".join(describe(i) for i in self.children(index, level)) + ")"

        value = 0xcbf29ce484222325
        for byte in describe(root).encode():
            value = (value ^ byte) * 0x100000001b3 & 0xffffffffffffffff
        return f"{value:016x}"

    @staticmethod
    def number(parser, properties, token):
        if not re.fullmatch(r"-?(?:\d+(?:\.\d*)?|\.\d+)" if parser in ("1", "2") else r"-?\d+", token):
            return False
        raw = bytes.fromhex(properties)
        kind = {"1": "f", "2": "d", "3": "i", "4": "q"}[parser]
        bounds = iter(struct.unpack(">" + kind * raw[0].bit_count(), raw[1:]))
        value = float(token)
        return not (raw[0] & 1 and value < next(bounds) or raw[0] & 2 and value > next(bounds))

    def registered(self, parser, properties, token):
        kinds = {"12": "block", "13": "block", "14": "item", "15": "item"}
        kind = kinds.get(parser)
        if parser == str(int(self.message) + 26):
            resource = bytes.fromhex(properties)[1:].decode().removeprefix("minecraft:")
            kind = {"entity_type": "entity", "mob_effect": "effect"}.get(resource, resource)
        if kind not in self.names or (parser == "15" and token.startswith("*")):
            return True
        name = re.split(r"[\[{]", token)[0].removeprefix("minecraft:")
        return name in self.names[kind]

    def accepts(self, line, level=4):
        if (line, level) in self.checked:
            return True
        tokens = list(words(line))
        for token in tokens:
            if token.startswith("@"):
                for kind in re.findall(r"(?:\[|,)type=!?(?:minecraft:)?([\w]+)(?=[,\]])", token):
                    if kind not in self.names["entity"]:
                        return False

        def walk(parent, at):
            if at == len(tokens):
                return int(self.nodes[parent][0]) & 4
            redirect = self.nodes[parent][5]
            if redirect != ".":
                parent = int(redirect)
            if not parent and (level, tokens[at]) not in self.allowed:
                return False
            for i in self.children(parent, level):
                _, name, parser, properties, _, _, _, _ = self.nodes[i]
                size = 1
                if parser == ".":
                    if name != tokens[at]:
                        continue
                elif not self.registered(parser, properties, tokens[at]):
                    continue
                elif parser == "0":
                    if tokens[at] not in ("true", "false"):
                        continue
                elif parser in ("1", "2", "3", "4") and not self.number(parser, properties, tokens[at]):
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
        if self.transfer:
            return [[10, "tx", "set_protocol", {"nextState": 3}]]
        if self.pending:
            return [[10, "status", "waiting", "select_known_packs"]]
        return [[10, "rx", "keep_alive", {}], [20, "tx", "select_known_packs", self.selection],
                [30, "rx", "configuration:add_resource_pack", {}]]

    def rows(self):
        return [["rx", "spawn_entity", {"entityId": i + 1, "type": i}] for i in range(4)] + [
                ["rx", "window_items", {"windowId": 1, "stateId": 7, "items": []}],
                ["rx", "open_window", {"windowId": 1, "inventoryType": 0}],
                ["rx", "statistics", {"entries": []}],
                ["rx", "recipe_book_add", {"entries": [{"recipe": {"displayId": 200, "category": 0, "display": {
                    "type": "crafting_shapeless", "data": {"result": {}}}}}]}]]

    def request(self, **request):
        if request["op"] == "raw":
            packet = bytes.fromhex(request["hex"])[0]
            assert packet in self.server.version.names["play_input"].values()

    def send(self, packet, **params):
        if packet == "chat_command":
            # The two direct permission probes deliberately include a hidden or incomplete root.
            level = self.server.settings.get("operators", {}).get(self.name, 0)
            hidden = level < 2 or not self.server.version.can("game_tests")
            if params["command"] == "test" or (params["command"] == "test stop" and hidden):
                assert not self.server.tree.accepts(params["command"], level)
            else:
                self.server.ask(params["command"], level)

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
        client.transfer = options.get("transfer", False)
        client.pending = options.get("defer_selection", False)
        client.selection = options.get("selection", b"").hex()
        self.clients.append(client)
        return client

    def ask(self, command, level=4):
        assert self.tree.accepts(command, level), (self.version.version, level, command)
        if command == "save-all flush":
            # Exercise the natural-transition branch including its sprint and rejoin.
            self.world.mkdir(exist_ok=True)
            (self.world / "level.dat").write_bytes(nbt.packed({"Data": {"rainTime": 1500, "Time": self.ticks}}))
        if command.startswith("op "):
            self.settings.setdefault("operators", {})[command.split()[1]] = self.settings.get(
                "properties", {}).get("op-permission-level", 4)
        if 'Command:"' in command:
            nested, _ = json.JSONDecoder().raw_decode(command.partition("Command:")[2])
            self.ask(nested, 2)
        return ["Test passed"]

    def answers(self, commands, **options):
        return [self.ask(command) for command in commands]

    command = ask
    raw = ask

    def setup(self, *commands):
        self.answers(line.lstrip("?") for line in commands)

    def pack(self, name, files):
        for path, text in files.items():
            if path.endswith(".nbt"):
                structure = nbt.parse(gzip.decompress(nbt.packed(text)))
                for block in structure["blocks"]:
                    if command := block.get("nbt", {}).get("Command"):
                        self.ask(command, 2)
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

    def wait(self, *args, timeout=None):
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
    def test_operator_levels(self):
        definitions = probes.load()
        version = next(iter(versions.load().values()))
        for name in ("commands/tests", "admin/protection"):
            with self.subTest(scene=name), tempfile.TemporaryDirectory() as tmp:
                world = definitions[name].data["world"]
                circuit = server.CircuitServer.__new__(server.CircuitServer)
                server.Server.__init__(circuit, version, Path(tmp) / "server", world, port=25565)
                circuit.binary, circuit.jar, circuit.packs = "unused", "unused", []
                circuit.builtin, circuit.turns = None, False
                circuit.launch = Mock()
                circuit.start()
                config = (circuit.directory / "circuit.properties").read_text().splitlines()
                self.assertIn("allow-local-commands=false", config)
                entries = json.loads((circuit.world / "ops.json").read_text())
                self.assertEqual({entry["name"]: entry["level"] for entry in entries}, {"ProbeOp": 4, **world["operators"]})
                operator, observer = Mock(), Mock()
                circuit.operator, circuit.frozen = operator, True
                circuit.mark_client(observer, "probe-mark-2-end")
                observer.request.assert_called_once_with(op="settle")
                observer.send.assert_not_called()
                operator.send.assert_called_with("chat_command", command="say probe-mark-2-end")

    def test_catalogue(self):
        guide = (ROOT / "tools/probe/PLAYER_SCENES.md").read_text()
        commands = re.findall(r"^\| `record_player_scene ([^`]+)`", guide, re.MULTILINE)
        selected = []
        for command in commands:
            args = cli.parser().parse_args(["run", "--server", "official", "--retries", "0", *command.split()])
            for probe in cli.chosen_probes(args).values():
                selected.append(probe.id)
                self.assertTrue(probe.module().__doc__)
                self.assertEqual(probe.seed, 0)
                self.assertGreater(probe.data["minutes"], 0)
                self.assertLessEqual(probe.data["minutes"], 10)
        self.assertEqual(len(set(SCENES)), len(SCENES))
        self.assertEqual(sorted(selected), sorted(SCENES))

    def test_recorded_replies(self):
        # Replay the shape used by progress/told, including both spellings of chat events.
        for version in versions.load().values():
            path = ROOT / f"tests/fixtures/probes/progress/told-{version}.jsonl"
            records = [json.loads(line) for line in path.read_text().splitlines()]
            cases = {row["case"]: row["value"] for row in records if "case" in row}
            holds = cases["the second criterion"]["holds"]
            replies = [[holds[key]] for key in ("score", "diamonds", "lying")]
            host = Mock()
            host.answers.return_value = replies
            self.assertEqual(views.check(host, "score", "count", "test"),
                             {"score": ["alice has 1 [done]"], "count": ["Test passed, count: 3"], "test": ["Test failed"]})
            rows = cases["both in one tick"]["alice"]
            message = next(row[1] for row in rows if row[0] == "chat")
            _, menu, slot = next(row for row in rows if row[0] == "set_slot")
            client, view = Mock(), views.View(host)
            client.rows.return_value = [["rx", "set_slot", {"windowId": menu, "slot": slot, "stateId": 9}],
                                        ["rx", "system_chat", {"content": message}]]
            self.assertEqual(view.read(client, views.CHAT), [["system_chat", {"content": message}]])
            view.click(client, menu, slot)
            client.click.assert_called_once_with(menu, slot, 0, 0, state=9)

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
        self.assertEqual(views.varint(200), b"\xc8\x01")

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

    def test_tree_digests(self):
        for version in versions.load().values():
            tree = Tree(version)
            roots = {tree.nodes[i][1]: i for i in tree.children(0, 4)}
            for (level, name), expected in tree.allowed.items():
                self.assertEqual(tree.digest(roots[name], level), expected, (version, level, name))

    def test_commands(self):
        definitions = probes.load()
        for version in versions.load().values():
            tree = Tree(version)
            self.assertFalse(tree.accepts("execute if block 1 2 stone"))
            self.assertFalse(tree.accepts("setblock 0 0 0 unknown_block"))
            self.assertFalse(tree.accepts("give @a unknown_item"))
            self.assertFalse(tree.accepts("summon unknown_entity"))
            self.assertFalse(tree.accepts("tick freeze", 2))
            self.assertFalse(tree.accepts("tick rate 0"))
            self.assertFalse(tree.accepts("give @a stick 0"))
            for name in SCENES:
                probe = definitions[name]
                with self.subTest(version=str(version), scene=name), tempfile.TemporaryDirectory() as tmp:
                    if version.missing(probe.requires):
                        continue
                    host = Console(version, tree, Path(tmp))
                    host.settings.update(copy.deepcopy(probe.data.get("world", {})))
                    self.seen = set()
                    context = probes.Context(probe, version, host, self, host)
                    module = probe.module()
                    if hasattr(module, "prepare"):
                        module.prepare(context)
                    with patch.object(server, "free_port", return_value=25566), \
                            patch.object(listing, "status", return_value="00"), patch.object(listing, "query", return_value=[]), \
                            patch.object(rcon, "Rcon", side_effect=ProbeError("refused")):
                        # remote imports the connection class when the script is loaded.
                        if name == "admin/remote":
                            module = probe.module()
                        runner.execute(module, context)
                    self.assertTrue(self.seen)
                    if name == "worlds/sky":
                        self.assertIn(("natural onset", 0), self.seen)

    def row(self, name, status, value=None, sample=0, reason=None):
        self.assertIn(status, ("observed", "not-applicable"), reason)
        self.assertNotIn((name, sample), self.seen)
        self.seen.add((name, sample))
        json.dumps(value, sort_keys=True)


if __name__ == "__main__":
    unittest.main()
