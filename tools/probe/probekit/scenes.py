# SPDX-License-Identifier: AGPL-3.0-only
"""Observations shared by the animal, door and village scenes."""
import re
import uuid

from . import ProbeError, snbt
from .clicking import HEARD, told
from .client import simple
from .server import OPERATOR
from .stage import Stage


def check(server, condition):
    lines = server.ask("execute if " + condition)
    for line in lines:
        if re.fullmatch(r"Test passed(?:, count: \d+)?", line):
            return True
        if line == "Test failed":
            return False
    raise ProbeError(f"no definite answer for {condition}: {lines}")


def value(lines):
    """A missing subject/path is different from a syntax error, silence or a cut answer."""
    for line in lines:
        if line.startswith(("No entity was found", "No player was found", "Found no elements matching ")):
            return None
        try:
            result = snbt.answer([line])
        except (IndexError, ValueError) as error:
            raise ProbeError(f"incomplete data: {line[:120]}") from error
        if result is not None:
            return result
    raise ProbeError(f"no data answer: {str(lines)[:180]}")


def fields(data, keys):
    return {key: data[key] for key in keys.split() if key in data} if data is not None else None


def handle(numbers):
    if not isinstance(numbers, list) or len(numbers) != 4:
        raise ProbeError("missing entity UUID")
    return str(uuid.UUID(bytes=b"".join(n.to_bytes(4, "big", signed=True) for n in numbers)))


def entity(server, who, keys):
    if server.kind != "circuit":
        return fields(value(server.ask(f"data get entity {who}")), keys)
    # Circuit answers for the fields of most creatures but not for all of them at once.
    if not check(server, "entity " + who):
        return None
    found = {}
    for key in keys.split():
        try:
            data = value(server.ask(f"data get entity {who} {key}"))
        except ProbeError:
            continue
        if data is not None:
            found[key] = data
    return found


def entities(server, selector, keys, dimension=None):
    """Read each subject separately in the same tick. Empty output alone would be ambiguous."""
    if not dimension and not check(server, "entity " + selector):
        return []
    where = f"in {dimension} " if dimension else ""
    if server.kind == "circuit":
        lines = server.ask(f"execute {where}as {selector} run data get entity @s UUID")
        bodies = [handle(value([line])) for line in lines if "has the following entity data: " in line]
        return [entity(server, who, keys) for who in bodies]
    if dimension:
        answer = server.ask(f"execute in {dimension} if entity {selector}")
        if "Test failed" in answer:
            return []
    lines = server.ask(f"execute {where}as {selector} run data get entity @s")
    found = [fields(value([line]), keys) for line in lines if "has the following entity data: " in line]
    if not found:
        raise ProbeError(f"missing data for {selector}")
    return found


def changed(log, tick, row):
    if not log or log[-1][1] != row:
        log.append([tick, row])


def player_slots(server, name="alice"):
    return value(server.ask(f"data get entity {name} Inventory"))


def full_inventory(server, name="alice", start=0):
    server.setup(*(f"item replace entity {name} container.{i} with stone 64" for i in range(start, 36)))


def owner(stage, name):
    return "Tame:1b,Owner:[I;" + ",".join(map(str, stage.uuid(name))) + "]"


def bed(x, z):
    return [f"setblock {x} -60 {z + 1} red_bed[facing=north,part=foot]",
            f"?setblock {x} -60 {z} red_bed[facing=north,part=head]"]


def hall(server, x=0, width=12, depth=10):
    server.setup(f"?fill {x-1} -61 -1 {x+width} -57 {depth} stone",
                 f"fill {x} -60 0 {x+width-1} -58 {depth-1} air")


BODY = ("spawn_entity", "entity_destroy", "entity_metadata", "entity_status", "animation", "entity_equipment",
        "entity_effect", "remove_entity_effect", "set_passengers", "attach_entity", "collect", "hurt_animation")
MENU = ("open_window", "trade_list", "close_window", "set_slot", "window_items", "experience", "set_player_inventory")


def park_operator(server):
    # Circuit sends commands as a player. Its tickets and presence would change the scene.
    if server.kind == "circuit":
        server.setup(f"gamemode spectator {OPERATOR}", f"tp {OPERATOR} -1600.5 -60 -1600.5")
        server.step()


class Scene(Stage):
    """Stage.read also runs inside id(), interact() and events(). Keep packets from those reads too."""
    def __init__(self, context, *names, packets=BODY):
        self.names = names
        self.packets = set(packets)
        self.sounds = context.reports.names("sound_event")
        self.items = context.reports.names("item")
        self.pending = {}
        park_operator(context.server)
        super().__init__(context, *names)
        self.setup("tick rate 1000")

    def clear(self, *places, **options):
        # Rejoining appends a client at the end. The positions still belong to the original names.
        self.players = {name: self.players[name] for name in self.names}
        super().clear(*places, **options)
        self.pending.clear()

    def item(self, stack):
        if not stack:
            return None
        number = stack.get("itemId", stack.get("id"))
        count = stack.get("itemCount", stack.get("count", 0))
        if not count:
            return None
        return {"id": self.items[number], "count": count,
                **{k: simple(v) for k, v in stack.items() if "component" in k.lower() and v}}

    def packet(self, name, p):
        if name in HEARD:
            return [told(p, name, self.sounds), {k: p[k] for k in ("x", "y", "z", "location", "entityId") if k in p}]
        if name == "spawn_entity":
            return [self.kinds[p["type"]], p["entityId"], p["objectUUID"], p["x"], p["y"], p["z"]]
        if name == "trade_list":
            return {**p, "trades": [{k: self.item(v) if k in ("inputItem1", "inputItem2", "outputItem") else v
                                     for k, v in trade.items()} for trade in p["trades"]]}
        if name == "window_items":
            return [p["windowId"], {str(i): self.item(v) for i, v in enumerate(p["items"]) if v.get("itemCount")},
                    self.item(p["carriedItem"])]
        if name == "set_slot":
            return [p["windowId"], p["slot"], self.item(p["item"])]
        return simple(p)

    def read(self):
        rows = super().read()
        for who, messages in rows.items():
            for way, name, params in messages:
                if way == "rx" and (name in self.packets or name in HEARD):
                    self.pending.setdefault(who, []).append([name, self.packet(name, params)])
        return rows

    def take(self):
        self.read()
        result, self.pending = self.pending, {}
        return result

    def stats(self, name, group, registry):
        client = self.players[name]
        client.send("client_command", actionId="request_stats")
        rows = [p["entries"] for way, packet, p in self.read()[name] if way == "rx" and packet == "statistics"]
        if not rows:
            raise ProbeError("no answer to request_stats")
        kinds = self.context.reports.names("stat_type")
        names = self.context.reports.names(registry)
        return {names[e["statisticId"]]: e["value"] for entries in rows for e in entries if kinds[e["categoryId"]] == group}


def journal(context, subjects, extra=()):
    """Install before startup. Copy only the fields at issue, logging a row on change at the start of a tick.
    subjects maps a label to (single entity selector, space-separated top-level fields). A missing subject
    leaves an empty compound. Extra commands can put block tests in scene:now state too.
    """
    sample = ["data modify storage scene:now state set value {}"]
    for label, (selector, keys) in subjects.items():
        sample += [f"data modify storage scene:now state.{label} set value {{}}",
                   "data modify storage scene:now source set value {}",
                   f"data modify storage scene:now source set from entity {selector}"]
        sample.extend(f"data modify storage scene:now state.{label}.{key} set from storage scene:now source.{key}"
                      for key in keys.split())
    sample.extend(extra)
    sample += ["execute store success score #change scene run data modify storage scene:now last set from storage scene:now state",
               "execute if score #change scene matches 1 run function scene:write"]
    context.server.pack("scene", {
        "function_tag:minecraft/tick.json": {"values": ["scene:gate"]},
        "function:scene/gate.mcfunction": "execute if score #on scene matches 1 run function scene:sample\n",
        "function:scene/count.mcfunction": "execute store result storage scene:log n int 1 run data get storage scene:log rows\n",
        "function:scene/sample.mcfunction": "\n".join(sample) + "\n",
        "function:scene/write.mcfunction": "\n".join([
            "data modify storage scene:log rows append from storage scene:now state",
            "execute store result storage scene:log rows[-1].game int 1 run time query gametime",
            "execute store result storage scene:log rows[-1].day int 1 run time query daytime"]) + "\n"})


def history(server, ticks, batch=200):
    """Bound the storage and read one row at a time. A cut list must never look like a shorter wait."""
    server.setup("?scoreboard objectives add scene dummy", "?data remove storage scene:now last",
                 "?data modify storage scene:log rows set value []", "scoreboard players set #on scene 1")
    rows = []
    try:
        for start in range(0, ticks, batch):
            server.step(min(batch, ticks - start))
            server.setup("function scene:count")
            count = value(server.ask("data get storage scene:log n"))
            if not isinstance(count, int) or not 0 <= count <= min(batch, ticks - start):
                raise ProbeError(f"bad tick log count {count}")
            if count:
                answers = server.answers([f"data get storage scene:log rows[{i}]" for i in range(count)], asking=True)
                rows += [value(answer) for answer in answers]
                server.setup("data modify storage scene:log rows set value []")
    finally:
        server.setup("scoreboard players set #on scene 0")
    if not rows or any(not r or "game" not in r or "day" not in r for r in rows):
        raise ProbeError("missing tick log or clock")
    return rows


def leave(stage):
    """Let player tickets expire while the scene is still force-loaded."""
    server = stage.server
    server.load(1600, 1600, 1615, 1615)
    for name in stage.players:
        stage.setup(f"tp {name} 1600.5 -60 1600.5")
    server.step()
    for client in stage.players.values():
        client.look(0, 0)


def unload(stage, x, z, witnesses, absent, *, parked=False, departure=None):
    """A negative loaded test alone need not mean the entity has gone."""
    server = stage.server
    if not parked:
        leave(stage)
    stage.setup("forceload remove all", "forceload add 1600 1600")
    try:
        for _ in range(60):
            if departure is None:
                server.step(10)
            else:
                departure.extend(history(server, 5))
            if not check(server, f"loaded {x} -60 {z}") and not any(check(server, "entity " + who) for who in witnesses):
                break
        else:
            raise ProbeError("column or subject still present")
        left = server.game_time()
        absent()
    finally:
        server.load(*stage.context.data["world"]["load"])
        stage.setup("forceload remove 1600 1600")
    for _ in range(40):
        server.step()
        if all(check(server, "entity " + who) for who in witnesses):
            return [left, server.game_time()]
    raise ProbeError("the subjects did not return")


def restart(stage):
    """Reopen this probe's world. Keep both clocks, including any free ticks during startup."""
    server = stage.server
    when = server.game_time()
    server.stop()
    if server.kind == "circuit":
        server.operator = None
    server.start()
    server.freeze()
    park_operator(server)
    stage.players = {name: server.join(name, want=("advancements",)) for name in stage.players}
    # A server counts the time that a login may take in ticks.
    server.setup("tick rate 1000")
    stage.ids.clear()
    server.step(3)
    return [when, server.game_time()]
