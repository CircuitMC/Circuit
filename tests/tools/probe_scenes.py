# SPDX-License-Identifier: AGPL-3.0-only
"""Dry execution of recording scenes, without a jar, client modules, sockets or subprocesses.

Check the recorded packet against the level-four digests and walk its literals, arguments and
redirects. Check names and properties against local tables. Only the argument forms used here are covered.
Answers here exercise the scripts, never serve as evidence for gameplay.
"""
from functools import lru_cache
import json
from pathlib import Path
import re
import struct
import unittest

from probekit import ProbeError, probes, runner, server, snbt, versions
from probekit.scenes import BODY, MENU, Scene, check, value

FIXTURES = Path(__file__).resolve().parents[1] / "fixtures"
SCENES = tuple(name for group in versions.catalogue()["village_scenes"].values() for name in group)


def registries(version):
    """Names from the recordings and the per-protocol tables used by Circuit."""
    protocol = versions.load()[version].protocol
    source = FIXTURES.parents[1] / f"src/protocol/content_{protocol}.cpp"
    blocks, items, actors = source.read_text().split("\n  {\n")[1:]
    states = {}
    for line in blocks.splitlines():
        if match := re.search(r'"minecraft:(\w+)"', line):
            states[match[1]] = {key: set(re.findall(r'"(\w+)"', values))
                                for key, values in re.findall(r'\{"(\w+)", \{([^}]*)}', line)}
    recorded = (FIXTURES / f"collision/conductor-{version}.txt").read_text()
    states = {name: states[name] for name in re.findall(r"^minecraft:(\w+) ", recorded, re.M)}
    sync = (FIXTURES / f"registries/java-{version}.txt").read_text()
    names = {kind: set(values.replace("minecraft:", "").split()) for kind, values in
             re.findall(r"^registry minecraft:(\w+) (.*)", sync, re.M)}
    suggestions = (FIXTURES / f"commands/suggestions-{version}.txt").read_text()
    effects = suggestions.split("? effect give @s \n", 1)[1].split("\n?", 1)[0]
    return {**names, "block": states, "item": set(re.findall(r'"minecraft:(\w+)"', items)),
            "entity_type": set(re.findall(r'"minecraft:(\w+)"', actors)),
            "mob_effect": set(re.findall(r"^\+ minecraft:(\w+)", effects, re.M))}


@lru_cache
def commands(version):
    packet = FIXTURES.parents[1] / "src/view" / ("command_tree_" + version.replace(".", "_") + ".inc")
    nodes = []
    for line in packet.read_text().split('R"tree(\n')[1].split(')tree"')[0].splitlines():
        flags, name, parser, props, hint, redirect, _, children = ("" if v == "." else v for v in line.split())
        edges = []
        for span in children.split(",") if children else ():
            bounds = span.split("-")
            edges.extend(range(int(bounds[0]), int(bounds[-1]) + 1))
        nodes.append((int(flags), name, parser, props, hint, int(redirect) if redirect else None, edges))

    # Same description and FNV-1a as tests/view/command_level_cases.cpp.
    def describe(i):
        flags, name, parser, props, hint, redirect, children = nodes[i]
        target = nodes[redirect][1] if redirect is not None else "-"
        fields = (name, str(flags), parser, props, "minecraft:" + hint if hint else "", target)
        return "|".join(fields) + "(" + ",".join(map(describe, children)) + ")"

    expected = dict(line.split()[1:] for line in (FIXTURES / f"commands/tree-{version}.txt").read_text().splitlines()
                    if line.startswith("4 "))
    for i in nodes[0][-1]:
        digest = 0xcbf29ce484222325
        for byte in describe(i).encode():
            digest = ((digest ^ byte) * 0x100000001b3) & 0xffffffffffffffff
        assert expected[nodes[i][1]] == f"{digest:016x}", nodes[i][1]
    return nodes, next(int(p) - 41 for _, name, p, *_ in nodes if name == "gamemode" and p), registries(version)


def selector(word, flags, names):
    if not word.startswith("@"):
        return re.fullmatch(r"[\w-]+", word)
    match = re.fullmatch(r"@([asep])(?:\[(.+)\])?", word)
    if not match or (flags & 2 and match[1] == "e"):
        return False
    limited = match[1] in "ps"
    for term in match[2].split(",") if match[2] else ():
        key, _, arg = term.partition("=")
        if key == "type":
            if arg.removeprefix("!").removeprefix("minecraft:") not in names["entity_type"]:
                return False
        elif key == "limit" and arg == "1":
            limited = True
        elif key == "nbt" and arg.startswith("{") and isinstance(snbt.read(arg), dict):
            continue
        elif key in ("x", "y", "z") and re.fullmatch(r"-?\d+", arg):
            continue
        elif key == "distance" and re.fullmatch(r"\d*\.\.\d*", arg):
            continue
        elif key not in ("tag", "name") or not re.fullmatch(r"!?\w+", arg):
            return False
    return not flags & 1 or limited


def state(word, names):
    match = re.fullmatch(r"(?:minecraft:)?(\w+)(?:\[(.+)\])?", word)
    if not match or match[1] not in names["block"]:
        return False
    options = names["block"][match[1]]
    for field in match[2].split(",") if match[2] else ():
        key, _, val = field.partition("=")
        if val not in options.get(key, ()):
            return False
    return True


def argument(kind, props, word, names):
    if kind in (1, 2, 3):
        if not re.fullmatch(r"-?\d+" if kind == 3 else r"-?\d+(?:\.\d+)?", word):
            return False
        bounds = bytes.fromhex(props)
        number = {1: ">f", 2: ">d", 3: ">i"}[kind]
        return (not bounds[0] & 1 or float(word) >= struct.unpack_from(number, bounds, 1)[0]) and (
                not bounds[0] & 2 or float(word) <= struct.unpack_from(number, bounds, len(bounds)-struct.calcsize(number))[0])
    if kind == 6:
        return selector(word, int(props, 16), names)
    if kind in (20, 21):
        return (kind != 20 or word.startswith("{")) and snbt.read(word) is not None
    if kind in (12, 13):
        return state(word, names)
    if kind == 14:
        item, bracket, component = word.partition("[")
        if item.removeprefix("minecraft:") not in names["item"]:
            return False
        if not bracket or component == "!minecraft:equippable]":
            return True
        if component.startswith("equippable={") and component.endswith("}]"):
            equip = snbt.read(component.removeprefix("equippable=")[:-1])
            return equip.get("slot") == "head" and equip["allowed_entities"].removeprefix("minecraft:") in names["entity_type"]
        return False
    if kind in (40, 45):
        table = "dimension_type" if kind == 40 else bytes.fromhex(props)[1:].decode().removeprefix("minecraft:")
        return word.removeprefix("minecraft:") in names[table]
    if kind in (35, 36, 46):
        return re.fullmatch(r"[a-z0-9_:/.-]+", word)
    forms = {0: "true|false", 5: r"\w+", 17: r".+", 22: r"(?:[\w.:\[\]\"-]|\[\{id:\"[\w:]+\"\}\])+", 23: r"\w+", 24: r"[\w:.]+",
             25: r"\+=", 30: r"[#@\w]+",
             33: r"weapon\.(?:mainhand|offhand)|armor\.(?:head|body)|container\.(?:[0-9]|[12]\d|3[0-5])|"
                 r"hotbar\.[0-8]|horse\.(?:chest|[0-9]|1[0-4])",
             38: r"-?\d+(?:\.\.\d*)?",
             41: "survival|creative|spectator", 42: r"\d+"}
    return kind in forms and re.fullmatch(forms[kind], word)


def verify(command, tree):
    nodes, shift, names = tree
    # Scene commands use compact SNBT (no embedded spaces).
    words = command.split()

    def accepts(i, at):
        flags, name, parser, props, _, redirect, children = nodes[i]
        if i:
            if at >= len(words):
                return False
            if not parser:
                if name != words[at]:
                    return False
                at += 1
            else:
                kind = int(parser) - (shift if int(parser) > 16 else 0)
                if kind in (8, 9, 10, 28):
                    n = 3 if kind in (8, 10) else 2
                    form = r"-?\d+" if kind in (8, 9) else r"-?\d+(?:\.\d+)?"
                    if at+n > len(words) or not all(re.fullmatch(form, v) for v in words[at:at+n]):
                        return False
                    at += n
                elif argument(kind, props, words[at], names):
                    at += 1
                else:
                    return False
        if at == len(words):
            return bool(flags & 4)
        if redirect is not None:
            children = nodes[redirect][-1]
        return any(accepts(child, at) for child in children)

    assert accepts(0, 0), command
    if words[0] == "fill":
        a, b, c, d, e, f = map(int, words[1:7])
        assert (abs(a-d)+1)*(abs(b-e)+1)*(abs(c-f)+1) <= 32768, command


class Client:
    def __init__(self, dry):
        self.dry = dry
        self.pending = []

    def send(self, packet, **params):
        if packet == "use_entity":
            self.pending.append(["rx", "open_window", {"windowId": 3}])
        if packet == "client_command":
            self.pending.append(["rx", "statistics", {"entries": []}])

    def use(self, *args):
        pass

    def sneak(self, *args):
        pass

    def use_on(self, *args, **kwargs):
        pass

    def look(self, *args):
        pass

    def close(self, *args):
        pass

    def click(self, *args, **kwargs):
        pass

    def request(self, **kwargs):
        pass

    def quit(self):
        pass

    def rows(self):
        out, self.pending = self.pending, []
        return out


class Dry(server.Server):
    def __init__(self, version, kind="official"):
        self.version, self.kind = version, kind
        self.world = FIXTURES / "anvil" / str(version)
        self.roles = {}
        self.roots = commands(str(version))
        self.calls, self.players, self.cases = set(), [], set()
        self.now = 0

    away = False

    def stop(self):
        self.players.clear()

    def start(self):
        pass

    def states(self):
        return {}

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
        if ticks == 20 and any('Tags:["one"]' in role for role in list(self.roles.values())[-2:]):
            self.players[-1].pending.append(["rx", "entity_status", {"entityId": 7, "entityStatus": 12}])
        if self.now == getattr(self, "crack", None):
            self.players[-1].pending.append(["rx", "block_break_animation", {"destroyStage": 1, "location": {"x": 8, "y": -40, "z": -3}}])

    def game_time(self):
        self.validate("time query gametime")
        return self.now

    def load(self, x, z, end_x, end_z):
        if x != 1600:
            self.away = False
        self.validate(f"forceload add {x} {z} {end_x} {end_z}")
        self.validate(f"execute if loaded {x} 0 {z}")

    def answers(self, commands, **options):
        return [self.reply(command) for command in commands]

    def reply(self, command):
        single = re.fullmatch(r"(data get entity \S+|execute .* run data get entity @s) ([A-Za-z]+)", command)
        if self.kind == "circuit" and single:
            # Circuit is asked for one field at a time.
            lines = self.whole(single[1])
            data = snbt.answer(lines)
            if isinstance(data, dict) and (single[2] in data or single[2] not in ("Inventory", "Pos", "ConversionTime", "UUID")):
                self.validate(command)
                return [lines[0].split(": ", 1)[0] + ": " + json.dumps(data[single[2]])] if single[2] in data \
                    else ["Found no elements matching " + single[2]]
        return self.whole(command)

    def whole(self, command):
        self.validate(command)
        found = re.search(r"UUID:\[I;7,0,0,(\d+)\]", command)
        if found:
            self.away = False
            self.roles[int(found[1])] = command
            for player in self.players:
                player.pending.append(["rx", "spawn_entity", {"type": 0, "entityId": 7, "x": 0, "y": 0, "z": 0,
                                       "objectUUID": f"00000007-0000-0000-0000-{int(found[1]):012x}"}])
        if command in ("forceload remove all", "forceload remove 320 0"):
            self.away = True
        if command == "tp eve 8.5 -39 8.5 0 0" or command.startswith("summon zombie 2.5 -40 -2.5 "):
            self.crack = self.now + 32
        if command.startswith("data get block"):
            return ["Dispenser has the following block data: {Items:[]}"]
        if command.startswith("data get storage"):
            contents = "1" if command.endswith(" n") else "{game:1,day:2,count:4,pillager:{Pos:[72d,-60d,8d]},item:{Item:{}},seller:{Offers:{Recipes:[{uses:0}]}}}" if "rows[" in command else "[]"
            return ["Storage scene:log has the following contents: " + contents]
        if command in ("data get entity @e[type=villager,limit=1] UUID", "data get entity @e[type=iron_golem,limit=1] UUID"):
            return ["Villager has the following entity data: [I;7,0,0,1]"]
        if command.startswith("data get entity alice active_effects["):
            return ['alice has the following entity data: {id:"minecraft:raid_omen",duration:595}'] if "raid_omen" in command \
                else ["Found no elements matching " + command.split(" ", 4)[4]]
        if command == "data get entity alice active_effects":
            return ['alice has the following entity data: [{id:"minecraft:raid_omen",duration:595}]']
        if command.startswith("execute as @e[type=husk]"):
            return ["Husk has the following entity data: {UUID:[I;7,0,0,1],CanBreakDoors:1b}"]
        if command.startswith("execute as ") and "run data get entity @s" in command:
            return ["Pillager has the following entity data: {UUID:[I;7,0,0,1],RaidId:2}"]
        if command == "data get entity @e[type=pillager,limit=1]":
            return ["Pillager has the following entity data: {UUID:[I;7,0,0,1],RaidId:2}"]
        if command == "data get entity @e[type=zombie_villager,limit=1]" or re.fullmatch("data get entity 00000007-[0-9a-f-]+", command):
            if self.away:
                return ["No entity was found"]
            role = self.roles.get(int(command[-12:], 16), "") if command.endswith(tuple("0123456789abcdef")) else ""
            extra = ",RaidId:2" if "CanJoinRaid:1b" in role else ""
            return ['Villager has the following entity data: {UUID:[I;7,0,0,1],ConversionTime:100,'
                    'Brain:{memories:{"minecraft:job_site":{},"minecraft:home":{}}}' + extra + '}']
        if command == "data get entity @e[type=villager,limit=1]":
            return ["Villager has the following entity data: {UUID:[I;7,0,0,1]}"]
        if command.startswith("data get entity"):
            body = {"UUID": "[I;1,2,3,4]", "Inventory": "[]", "Pos": "[6d,-40d,8d]", "ConversionTime": "100", "Offers.Recipes": '[{buy:{id:"minecraft:emerald",count:1}}]'}.get(command.split()[-1], '{Age:0,Brain:{memories:{"minecraft:job_site":{}}}}')
            return ["Cow has the following entity data: " + body]
        if command.startswith("execute in") and " if entity " in command:
            return ["Test failed"]
        if command == "execute if entity @e[type=pillager,nbt={PatrolLeader:1b}]":
            return ["Test passed, count: 1"] if self.now < 800 else ["Test failed"]
        if command.startswith("execute if"):
            return ["Test failed"] if self.away or "type=item" in command else ["Test passed"]
        return []

    def row(self, name, status, result=None, **options):
        assert status == "observed", (name, options)
        assert name not in self.cases, name
        self.cases.add(name)
        json.dumps(result, sort_keys=True)


class SceneTests(unittest.TestCase):
    def test_index(self):
        self.assertEqual(set(versions.catalogue()["village_scenes"]), {"Doors", "Raids", "Villagers", "Breeding", "Merchants"})
        self.assertEqual(len(SCENES), len(set(SCENES)))
        catalogue = probes.load()
        for name in SCENES:
            probe = catalogue[name]
            self.assertIn("entity_data", probe.requires)
            self.assertIn(str(probe.seed), probe.module().__doc__)

    def test_scenes(self):
        catalogue = probes.load()
        for version in versions.load().values():
            for name in SCENES:
                probe = catalogue[name]
                self.assertLessEqual(probe.data["minutes"], 10)
                self.assertIsNone(version.missing(probe.requires))
                for kind in ("official", "circuit"):
                    with self.subTest(version=version, name=name, kind=kind):
                        module = probe.module()
                        dry = Dry(version, kind)
                        context = probes.Context(probe, version, dry, dry, dry)
                        if hasattr(module, "prepare"):
                            module.prepare(context)
                        runner.execute(module, context)
                        self.assertTrue(dry.cases)

    def test_saved_raid(self):
        from probekit.raids import saved
        for version in versions.load().values():
            data = saved(Dry(version))
            rows = data.get("raids", data.get("Raids"))
            self.assertEqual(len(rows), 1)
            self.assertEqual(rows[0].get("center", [rows[0].get(k) for k in ("CX", "CY", "CZ")]), [9, -60, 76])

    def test_viewers(self):
        # Both stack shapes used by villages/trading and both sound encodings used by clicking.
        for version in versions.load().values():
            dry = Dry(version)
            context = probes.Context(probes.load()["villages/promotions"], version, dry, dry, dry)
            stage = Scene(context, "alice", "bob", packets=BODY + MENU)
            stage.sounds = {0: "event.raid.horn"}
            stage.items = {11: "emerald", 42: "clock"}
            entry = {"inputItem1": {"id": 11, "count": 24}, "inputItem2": None, "demand": 1,
                     "outputItem": {"itemId": 42, "itemCount": 1, "components": [{"type": "custom_data"}]}}
            dry.players[0].pending += [["rx", "trade_list", {"trades": [entry]}],
                                       ["rx", "window_items", {"windowId": 2, "items": [{"itemCount": 0}, entry["outputItem"]],
                                                                "carriedItem": {"itemCount": 0}}]]
            for player, sound in zip(dry.players, ({"sound": {"soundId": 0}}, {"soundId": 1})):
                player.pending.append(["rx", "sound_effect", {**sound, "soundCategory": 2, "volume": 64, "pitch": 1, "x": 128}])
            stage.read()
            view = stage.take()
            trade = view["alice"][0][1]["trades"][0]
            self.assertEqual(trade["inputItem1"], {"id": "emerald", "count": 24})
            self.assertIsNone(trade["inputItem2"])
            self.assertEqual(trade["outputItem"], {"id": "clock", "count": 1, "components": [{"type": "custom_data"}]})
            self.assertEqual(view["alice"][1][1], [2, {"1": trade["outputItem"]}, None])
            self.assertEqual(view["alice"][-1], view["bob"][0])
            self.assertEqual(view["bob"][0][1], ["event.raid.horn 2 64 1", {"x": 128}])
            self.assertEqual(stage.take(), {})
            stage.players.pop("alice").quit()
            stage.players["alice"] = dry.join("alice")
            stage.clear((.5, .5), (3.5, .5))
            self.assertEqual(list(stage.players), ["alice", "bob"])

    def test_invalid_commands(self):
        for version in versions.load():
            for command in ("execute if loaded 1 2", "item replace entity alice weapon.mainhand with wheat 0",
                            "data get entity @e[type=cow] Age", "execute as @s run time query missing",
                            "gamerule mobGriefing maybe", "tick rate 20000", "summon cow 1 2 3 {Age:",
                            "setblock 1 2 3 oak_door[half=bottom]", "effect give alice bad_omens",
                            "execute if entity @e[type=huks]", "summon missing_animal 0 0 0",
                            "item replace entity alice weapon.mainhand with cows 4",
                            "item replace entity alice hotbar.9 with wheat"):
                with self.assertRaises((AssertionError, IndexError, ValueError), msg=command):
                    verify(command, commands(version))

    def test_entity_fields(self):
        # Recorded output for a newly summoned body, without the common prefixes.
        tables = (FIXTURES.parents[1] / "src/server/entity_defaults.cpp").read_text()
        for version in versions.load().values():
            rows = tables.split(f'saved_{version.protocol} = R"~(')[1].split(')~";')[0]
            examples = {line.split()[0]: line.split(" ", 2)[2] for line in rows.splitlines() if not line.startswith("=")}
            for kind, keys in {
                "villager": "FoodLevel Inventory Gossips LastRestock RestocksToday Xp VillagerData",
                "zombie_villager": "ConversionTime IsBaby Xp VillagerData",
                "wandering_trader": "DespawnDelay", "trader_llama": "DespawnDelay Strength",
                "iron_golem": "AngerTime PlayerCreated", "pillager": "CanJoinRaid PatrolLeader Patrolling Wave",
                "husk": "CanBreakDoors InWaterTime DrownedConversionTime", "piglin": "TimeInOverworld",
                "mooshroom": "Type", "cow": "InLove Age ForcedAge", "cat": "variant Sitting CollarColor",
                "wolf": "variant Sitting CollarColor", "item_frame": "Facing", "llama": "ChestedHorse Strength",
            }.items():
                with self.subTest(version=version, kind=kind):
                    row = value([f"{kind} has the following entity data: " + examples[kind]])
                    self.assertLessEqual(set(keys.split()), set(row))

    def test_recorded_replies(self):
        for version in versions.load():
            # Use the actual styled argument of the recorded command reply as the SNBT.
            for file, kind, expected in (("sdata", "entity", {"id": "minecraft:diamond", "count": 3}),
                                         ("blocks", "block", [{"id": "minecraft:stone", "Slot": 0, "count": 3}]),
                                         ("snbt", "storage", {"a": 1, "b": 2, "c": 3, "d": 4, "e": 5})):
                lines = (FIXTURES / f"commands/{file}-{version}.txt").read_text().splitlines()
                replies = [line[2:] for line in lines if line.startswith('< {translate:"commands.data.' + kind + '.query"')]
                match = {"entity": "minecraft:diamond", "block": "minecraft:stone"}
                reply = replies[1] if kind == "storage" else next(line for line in replies if match[kind] in line)
                part = snbt.read(reply)["with"][-1]
                what = "contents" if kind == "storage" else f"{kind} data"
                self.assertEqual(value([f"x has the following {what}: " + server.render(part, {})]), expected)
            rows = (FIXTURES / f"probes/progress/event_facts-{version}.jsonl").read_text().splitlines()
            cow = next(json.loads(line)["value"] for line in rows if '"breed cow, fed by alice and bob"' in line)
            dry = Dry(version)
            dry.ask = lambda command: cow["count"]
            self.assertTrue(check(dry, "entity @e[type=cow]"))
            dry.ask = lambda command: cow["eggs"]
            self.assertFalse(check(dry, "entity @e[type=item]"))
        for reply in ("No entity was found", "No player was found", "Found no elements matching Foo"):
            self.assertIsNone(value([reply]))
        for missing in ([], ["Invalid command"], ["Cow has the following entity data: {Age:"]):
            with self.assertRaises(ProbeError):
                value(missing)
