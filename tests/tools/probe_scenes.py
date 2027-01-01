# SPDX-License-Identifier: AGPL-3.0-only
"""Dry execution of recording scenes, without a jar, client modules, sockets or subprocesses.

The command trees record permission levels and subtree digests, not Brigadier nodes. Check
roots against those files and separately check the restricted command forms the scenes use.
Answers here exercise the scripts, never serve as evidence for gameplay.
"""
import json
from pathlib import Path
import re
import unittest

from probekit import ProbeError, probes, runner, server, snbt, versions
from probekit.scenes import check, value

FIXTURES = Path(__file__).resolve().parents[1] / "fixtures"
SCENES = ("creatures/feeding", "creatures/parents")


def commands(version):
    return {line.split()[1] for line in (FIXTURES / f"commands/tree-{version}.txt").read_text().splitlines()
            if line.startswith("4 ")}


POS = r"-?\d+(?:\.\d+)? -?\d+(?:\.\d+)? -?\d+(?:\.\d+)?"
FORMS = {
    "tick": r"freeze|rate \d+|step \d+",
    "gamerule": r"\w+ (?:true|false|\d+)",
    "forceload": r"(?:add|remove) -?\d+ -?\d+(?: -?\d+ -?\d+)?|remove all",
    "kill": r"\S+",
    "gamemode": r"(?:survival|creative|spectator) \w+",
    "tp": rf"\S+ {POS}(?: -?\d+ -?\d+)?",
    "time": r"set (?:noon|midnight|\d+)|query (?:daytime|gametime)",
    "ride": r"\w+ dismount",
    "item": r"replace entity \S+ (?:weapon\.(?:mainhand|offhand)|container\.(?:[12]?\d|3[0-5])) with \S+(?: \d+)?",
    "clear": r"\w+",
    "effect": r"clear \w+|give \S+ \w+ (?:infinite|\d+) \d+ true",
    "advancement": r"revoke \S+ (?:everything|only \S+)",
    "fill": rf"{POS} {POS} \S+(?: (?:hollow|replace \S+))?",
    "setblock": rf"{POS} \S+",
    "summon": rf"\w+ {POS}(?: \{{.*\}})?",
    "scoreboard": r"objectives add scene dummy|players set #on scene [01]",
    "function": r"\w+:\w+",
    "data": r"get (?:storage|entity) \S+(?: \S+)?|remove storage \S+ \S+|"
            r"modify (?:storage|entity) \S+ \S+ (?:append|set) (?:from (?:entity|storage) \S+(?: \S+)?|value .+)",
}
CLAUSE = (r"(?:as \S+|if (?:entity \S+|loaded " + POS + r"|score #\w+ scene matches \d+)|"
          r"store (?:success|result) (?:storage \S+ \S+ int 1|score #\w+ scene))")


def verify(command, roots):
    root, _, args = command.partition(" ")
    assert root in roots, command
    if root == "execute":
        clauses, _, nested = args.partition(" run ")
        assert re.fullmatch(rf"{CLAUSE}(?: {CLAUSE})*", clauses), command
        if nested:
            verify(nested, roots)
        return
    assert re.fullmatch(FORMS[root], args), command
    if root == "summon" and "{" in command:
        snbt.read(command[command.index("{"):])
    if root == "data" and " value " in command:
        snbt.read(command.split(" value ", 1)[1])
    if root == "data" and "entity @e" in command:
        assert "limit=1" in command, command
    if root == "fill":
        a, b, c, d, e, f = map(int, args.split()[:6])
        assert (abs(a-d)+1)*(abs(b-e)+1)*(abs(c-f)+1) <= 32768, command


class Client:
    def __init__(self, dry):
        self.dry = dry
        self.pending = []

    def send(self, packet, **params):
        if packet == "client_command":
            self.pending.append(["rx", "statistics", {"entries": []}])

    def quit(self):
        pass

    def rows(self):
        out, self.pending = self.pending, []
        return out


class Dry(server.Server):
    def __init__(self, version):
        self.version = version
        self.roots = commands(version)
        self.calls, self.players, self.cases = set(), [], set()
        self.now = 0

    def names(self, key):
        return {0: "cow"}

    def join(self, *args, **kwargs):
        self.players.append(Client(self))
        return self.players[-1]

    def pack(self, name, files):
        for path, body in files.items():
            if path.endswith(".mcfunction"):
                for line in body.splitlines():
                    self.validate(line)

    def validate(self, command):
        if command not in self.calls:
            verify(command, self.roots)
            self.calls.add(command)

    def step(self, ticks=1):
        self.validate(f"tick step {ticks}")
        self.now += ticks

    def game_time(self):
        return self.now

    def load(self, x, z, end_x, end_z):
        self.validate(f"forceload add {x} {z} {end_x} {end_z}")

    def answers(self, commands, **options):
        return [self.reply(command) for command in commands]

    def reply(self, command):
        self.validate(command)
        found = re.search(r"UUID:\[I;7,0,0,(\d+)\]", command)
        if found:
            for player in self.players:
                player.pending.append(["rx", "spawn_entity", {"type": 0, "entityId": 7, "x": 0, "y": 0, "z": 0,
                                       "objectUUID": f"00000007-0000-0000-0000-{int(found[1]):012x}"}])
        if command.startswith("data get storage"):
            contents = "1" if command.endswith(" n") else "{game:1,day:2}" if "rows[" in command else "[]"
            return ["Storage scene:log has the following contents: " + contents]
        if command.startswith("data get entity"):
            body = {"UUID": "[I;1,2,3,4]", "Inventory": "[]"}.get(command.split()[-1], "{Age:0}")
            return ["Cow has the following entity data: " + body]
        if command.startswith("execute if"):
            return ["Test failed"]
        return []

    def row(self, name, status, result=None, **options):
        assert status == "observed", (name, options)
        assert name not in self.cases, name
        self.cases.add(name)
        json.dumps(result, sort_keys=True)


class SceneTests(unittest.TestCase):
    def test_scenes(self):
        catalogue = probes.load()
        for version in versions.load().values():
            for name in SCENES:
                with self.subTest(version=version, name=name):
                    probe = catalogue[name]
                    self.assertLessEqual(probe.data["minutes"], 10)
                    self.assertIsNone(version.missing(probe.requires))
                    module = probe.module()
                    dry = Dry(version)
                    context = probes.Context(probe, version, dry, dry, dry)
                    if hasattr(module, "prepare"):
                        module.prepare(context)
                    runner.execute(module, context)
                    self.assertTrue(dry.cases)

    def test_recorded_replies(self):
        for version in versions.load():
            # Use the actual styled argument of the recorded command reply as the SNBT.
            for file, kind, expected in (("sdata", "entity", {"id": "minecraft:diamond", "count": 3}),
                                         ("snbt", "storage", {"a": 1, "b": 2, "c": 3, "d": 4, "e": 5})):
                lines = (FIXTURES / f"commands/{file}-{version}.txt").read_text().splitlines()
                replies = [line[2:] for line in lines if line.startswith('< {translate:"commands.data.' + kind + '.query"')]
                reply = next(line for line in replies if "minecraft:diamond" in line) if kind == "entity" else replies[1]
                part = snbt.read(reply)["with"][1]
                what = "entity data" if kind == "entity" else "contents"
                self.assertEqual(value([f"x has the following {what}: " + server.render(part, {})]), expected)
            rows = (FIXTURES / f"probes/progress/event_facts-{version}.jsonl").read_text().splitlines()
            cow = next(json.loads(line)["value"] for line in rows if '"breed cow, fed by alice and bob"' in line)
            dry = Dry(version)
            dry.ask = lambda command: cow["count"]
            self.assertTrue(check(dry, "entity @e[type=cow]"))
            dry.ask = lambda command: cow["eggs"]
            self.assertFalse(check(dry, "entity @e[type=item]"))
        for missing in ([], ["Invalid command"], ["Cow has the following entity data: {Age:"]):
            with self.assertRaises(ProbeError):
                value(missing)
