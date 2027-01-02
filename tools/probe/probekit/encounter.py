# SPDX-License-Identifier: AGPL-3.0-only
"""Watch both sides of an encounter. Each interval has N+1 frames and N tick delimiters.

Frame 0 is just before the first world tick. Frame N is read with the clock frozen again.
Packets numbered 0 precede the first delimiter (including responses to the initiating click).
Players can take extra turns while the world is frozen. Keep their effect durations and impulses
as observed, and never infer player timers by counting frozen intervals.
"""
import json
import re
import zlib
from pathlib import Path
from uuid import UUID

from . import ProbeError, Unsupported, nbt, snbt
from .clicking import told
from .client import simple
from .placing import TARGET, changed_cells
from .server import core, offline_uuid

MARK = "encounter-tick"
PART = 10
LOG = "storage watch:log"
FRAME = f"{LOG} frames[-1]"
PLAYER = ("UUID Pos Rotation Motion Health Fire HurtTime DeathTime active_effects Inventory SelectedItem "
          "Dimension RootVehicle playerGameType XpTotal foodLevel SpawnDimension SpawnX SpawnY SpawnZ seenCredits")
SKIP = {"system_chat", "player_chat", "profileless_chat", "declare_recipes", "time_update", "set_time",
        "entity_head_rotation", "entity_look", "rel_entity_move", "entity_move_look", "update_attributes",
        "playerlist_header"}


def robust(server, name, health):
    """Commands that raise a player's health, for a fight that must not end early. Circuit lends the same by an effect."""
    if server.kind == "circuit":
        return f"effect give {name} health_boost infinite {(health - 20) // 4 - 1} true"
    return f"attribute {name} max_health base set {health}"


def prepare(context, kinds="", blocks=None, checks=None, actions=(), files=None):
    """Group by type even when replacement loses tags. A block or check can name a dimension.
    'actions' run after the snapshot, before the entities move. The storage is local to this probe.
    """
    sample = [f"data modify {LOG} frames append value {{}}",
              f"execute store result {FRAME}.time int 1 run time query gametime",
              f"execute store result {FRAME}.day int 1 run time query daytime"]
    for kind in kinds.split():
        sample.append(f"execute as @e[type={kind}] run data modify {FRAME}.{kind} append from entity @s")
    players = context.data.get("players", [])
    # Circuit bounds the reads of one call and copies single fields of a player, never the whole.
    whole = context.server.kind != "circuit"
    if whole:
        sample += [f"execute as @a[name={name}] run function watch:{name}" for name in players]
    for key, place in (blocks or {}).items():
        where, _, pos = place.rpartition(" in ")
        prefix = f"execute in {where} run " if where else ""
        sample.append(f"{prefix}data modify {FRAME}.{key} set from block {pos}")
    for key, test in (checks or {}).items():
        sample.append(f"execute store success {FRAME}.{key} byte 1 {test}")
    pack = {
        "function_tag:minecraft/tick.json": {"values": ["watch:gate"]},
        "function:watch/gate.mcfunction": f"execute if data {LOG} on run function watch:tick\n",
        "function:watch/tick.mcfunction": "\n".join([
            f'tellraw @a "{MARK}"', "function watch:sample", *actions, ""]),
        "function:watch/sample.mcfunction": "\n".join(sample) + "\n",
    }
    if not whole:
        pack["function_tag:minecraft/tick.json"]["values"] += [f"watch:gate_{name}" for name in players]
        for name in players:
            pack[f"function:watch/gate_{name}.mcfunction"] = \
                f"execute if data {LOG} on as @a[name={name}] run function watch:{name}\n"
    source = "storage watch:now p." if whole else "entity @s "
    for name in context.data.get("players", []):
        pack[f"function:watch/{name}.mcfunction"] = "\n".join([
            *(["data modify storage watch:now p set from entity @s"] if whole else []),
            *(f"data modify {FRAME}.{name}.{key} set from {source}{key}" for key in PLAYER.split()), ""])
    context.server.pack("watch", pack | (files or {}))


def passed(lines):
    """A negative test is a result. A parser error, an unloaded block or silence isn't."""
    for line in lines:
        if re.fullmatch(r"Test passed(, count: [0-9]+)?", line):
            return True
        if line == "Test failed":
            return False
    raise ProbeError(f"expected a conditional result, got {lines!r}")


def data(server, source):
    value = snbt.answer(server.ask(f"data get {source}"))
    if value is None:
        raise ProbeError(f"no data for {source}")
    return value


def loaded(server, dimension, x, z, last_x, last_z):
    """Wait for every column of a dimension-specific setup, including the interior of a fill."""
    pending = [f"execute in {dimension} if loaded {a*16} 64 {b*16}" for a in range(x >> 4, (last_x >> 4) + 1)
               for b in range(z >> 4, (last_z >> 4) + 1)]
    for _ in range(60):
        pending = [cmd for cmd, answer in zip(pending, server.answers(pending), strict=True)
                   if not passed(answer)]
        if not pending:
            return
        server.step(20)
    raise ProbeError(f"columns still missing in {dimension} near {pending[0]}")


def chunks(server, dimension="", directory="region"):
    """Read completed chunks of a flushed world. Only the game's ordinary region files are used."""
    region = server.world / dimension / directory
    if not region.is_dir():
        raise Unsupported("this observation needs saved Anvil chunks")
    for path in sorted(region.glob("r.*.mca")):
        with path.open("rb") as handle:
            table = handle.read(4096)
            for at in range(0, len(table), 4):
                offset = int.from_bytes(table[at:at + 3], "big") * 4096
                if offset:
                    handle.seek(offset)
                    size = int.from_bytes(handle.read(4), "big")
                    if handle.read(1) != b"\x02":
                        raise ProbeError(f"unexpected compression in {path.name}")
                    yield nbt.parse(zlib.decompress(handle.read(size - 1)))


def devices(server, *kinds, dimension=""):
    server.setup("save-all flush")
    return [device for chunk in chunks(server, dimension) for device in chunk.get("block_entities", [])
            if device["id"].removeprefix("minecraft:") in kinds]


def saved_entities(server, *kinds, dimension=""):
    if server.kind != "official":
        return None
    server.setup("save-all flush")
    return [e for chunk in chunks(server, dimension, "entities") for e in chunk.get("Entities", [])
            if e["id"].removeprefix("minecraft:") in kinds]


def uuid(server, name):
    """The identity of an offline player, as four numbers."""
    value = UUID(offline_uuid(name)).bytes
    return "[I;" + ",".join(str(int.from_bytes(value[n:n + 4], "big", signed=True)) for n in range(0, 16, 4)) + "]"


def full(server, name):
    server.setup(f"?clear {name}", f"give {name} cobblestone 2304")


def dig(client, pos, status=0):
    client.sequence += 1
    client.send("block_dig", status=status, location=dict(zip("xyz", pos)), face=1, sequence=client.sequence)


def damage_types(version):
    # A synchronized registry. Its packet order is absent from the built-in registry report.
    fixture = Path(__file__).resolve().parents[3] / "tests/fixtures/registries" / f"{version.manifest}.txt"
    if fixture.is_file():
        for line in fixture.read_text().splitlines():
            if line.startswith("registry minecraft:damage_type "):
                return {i: key.removeprefix("minecraft:") for i, key in enumerate(line.split()[2:])}
    return {}


class Watch:
    def __init__(self, context, join=True):
        self.server, self.context = context.server, context
        self.kinds, self.sounds, self.items = (context.reports.names(kind) for kind in ("entity_type", "sound_event", "item"))
        self.effects = context.reports.names("mob_effect")
        self.damage = damage_types(context.version)
        self.states = context.reports.states()
        self.players, self.latest = {}, {}    # the network id of the last body of each kind
        self.server.setup("tick rate 200")
        if join:
            for name in context.data.get("players", []):
                self.join(name)

    def join(self, name):
        # The pack of the watch leaves Circuit without definitions for a client that does not know the core pack;
        # such a client cannot follow into another dimension.
        known = {"selection": core(self.context.version)} if self.server.kind == "circuit" else {}
        self.players[name] = self.server.join(name, **known)
        return self.players[name]

    def leave(self, name):
        self.players.pop(name).quit()

    def respawn(self, name):
        client = self.players[name]
        client.send("client_command", actionId="perform_respawn")
        self.server.step(5)
        if self.context.version.can("player_loaded_packet"):
            client.send("player_loaded")
        client.look(0, 0)

    def restart(self):
        """Use the same world. The first sample after start records how much time elapsed."""
        names = list(self.players)
        self.server.stop()
        self.players.clear()
        if self.server.kind == "circuit":
            self.server.operator = None
        self.server.start()
        self.server.freeze()
        self.server.setup("tick rate 200")
        for name in names:
            self.join(name)

    def discard(self):
        for client in self.players.values():
            for way, packet, params in client.rows():
                self.notice(way, packet, params)

    def notice(self, way, packet, params):
        if way == "rx" and packet == "spawn_entity" and "entityId" in params:
            self.latest[self.kinds[params["type"]].removeprefix("minecraft:")] = params["entityId"]

    def packets(self, client, ticks, chat):
        tick, events = 0, []
        for way, packet, params in client.rows():
            self.notice(way, packet, params)
            if way != "rx" or ":" in packet:
                continue
            if packet == "system_chat":
                if MARK in json.dumps(params):
                    tick += 1
                    continue
                if chat:
                    events.append([tick, packet, simple(params["content"])])
                continue
            if packet in SKIP:
                continue
            if packet in ("block_change", "multi_block_change"):
                for offset, state in changed_cells([(way, packet, params)], self.states):
                    events.append([tick, "block", [a + b for a, b in zip(TARGET, offset)], state])
            elif packet in ("sound_effect", "entity_sound_effect"):
                events.append([tick, packet, told(params, packet, self.sounds),
                               {k: v for k, v in params.items() if k in ("x", "y", "z", "entityId")}])
            else:
                value = simple(params)
                if packet == "spawn_entity":
                    value["type"] = self.kinds[params["type"]]
                if packet == "damage_event" and "sourceTypeId" in params:
                    value["sourceType"] = self.damage.get(params["sourceTypeId"])
                if packet in ("entity_effect", "remove_entity_effect") and "effectId" in params:
                    value["effect"] = self.effects[params["effectId"]]
                if packet in ("set_slot", "window_items", "entity_equipment", "entity_metadata"):
                    self.name_items(value)
                events.append([tick, packet, value])
        if tick != ticks:
            raise ProbeError(f"{client.name} saw {tick} of {ticks} tick delimiters")
        return {"entity": client.entity, "events": events}

    def name_items(self, value):
        if isinstance(value, list):
            for one in value:
                self.name_items(one)
        if isinstance(value, dict):
            if "itemId" in value:
                value["itemId"] = self.items[value["itemId"]]
            for one in value.values():
                self.name_items(one)

    def frames(self, count=None):
        if self.server.kind == "circuit":
            if count is None:
                return data(self.server, f"{LOG} frames")
            # One answer holds no whole fight.
            return [data(self.server, f"{LOG} frames[{n}]") for n in range(count)]
        # As in TickRecorder, avoid a console line containing the entire fight.
        self.server.setup("save-all flush")
        path = self.server.world / self.context.version.path("command_storage").format(namespace="watch")
        if not path.is_file():
            raise ProbeError("no saved observations")
        return nbt.read(path)["data"]["contents"].get("log", {}).get("frames", [])

    def take(self, ticks, chat=False):
        server = self.server
        if server.kind == "circuit" and ticks > PART:
            # One storage of Circuit holds 256 KiB. Read a long interval in parts, with two unseen ticks between them.
            whole, done = {"frames": [], "views": {}}, 0
            while done < ticks:
                size = min(PART, ticks - done)
                part = self.take(size, chat)
                whole["frames"] += part["frames"]
                for name, view in part["views"].items():
                    events = whole["views"].setdefault(name, {"entity": view["entity"], "events": []})["events"]
                    events += [[event[0] + done, *event[1:]] for event in view["events"]]
                done += size
            return whole
        if server.kind == "official":
            for client in self.players.values():
                client.request(op="settle")
        server.setup(f"data modify {LOG} frames set value []")
        if ticks:
            server.setup(f"data modify {LOG} on set value 1b")
            try:
                server.step(ticks)
            finally:
                if server.kind != "circuit":
                    server.setup(f"data remove {LOG} on")
        def views():
            return {name: self.packets(client, ticks, chat) for name, client in self.players.items()}

        if server.kind == "circuit":
            # A frozen Circuit answers after its next tick, and only with no change left to make. So two ticks pass unseen
            # between two intervals; the first takes the last sample at its start.
            views = views()
            server.setup(f"data modify {LOG} on set value 1b")
            server.step(1)
            self.discard()
            server.setup(f"data remove {LOG} on")
            server.step(1)
        else:
            server.setup("function watch:sample")
            views = views()
        frames = self.frames(ticks + 1)
        if len(frames) != ticks + 1 or any(frame.get("time") != frames[0].get("time", -1) + n
                                           for n, frame in enumerate(frames)):
            raise ProbeError(f"missing or nonconsecutive world samples for {ticks} ticks: "
                             f"{[frame.get('time') for frame in frames]}")
        return {"frames": frames, "views": views}

    def clear(self, *commands):
        server = self.server
        server.setup("?kill @e[type=!player]")
        server.step(22)
        server.setup("?kill @e[type=!player]", *commands)
        server.step(2)
        self.discard()


def travel(watch, name, dimension, destination):
    server = watch.server
    server.setup(f"execute in {dimension} run tp {name} {destination}")
    server.step(2)
    if server.version.can("player_loaded_packet"):
        watch.players[name].send("player_loaded")
    watch.players[name].look(0, 0)
