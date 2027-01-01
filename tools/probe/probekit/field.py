# SPDX-License-Identifier: AGPL-3.0-only
"""Measurements for creature trials. Sample before each turn and once more with the clock stopped.

Build one small compound per observation in scratch storage. Only one append touches the growing
list. A missing optional field is absent, a missing clock or a missing log is a broken experiment.
"""
import re

from . import ProbeError, nbt, snbt
from .clicking import told
from .client import simple

BODY = ("Pos", "Motion", "OnGround", "Health", "HurtTime")
GEAR = ("equipment", "drop_chances", "HandItems", "ArmorItems", "HandDropChances", "ArmorDropChances")
MARK = "field-turn"


def data(server, source):
    answer = server.ask(f"data get {source}")
    value = snbt.answer(answer)
    if value is None:
        raise ProbeError(f"no data for {source}: {answer!r}"[:240])
    return value


def passed(server, condition, dimension=None):
    where = f"in {dimension} " if dimension else ""
    answer = server.ask(f"execute {where}if {condition}")
    for line in answer:
        if line == "Test failed":
            return False
        if re.fullmatch(r"Test passed(, count: \d+)?", line):
            return True
    raise ProbeError(f"no test result for {condition}: {answer!r}"[:240])


def clear(server):
    """Let dying bodies leave, then remove their drops before the next trial."""
    server.setup("?kill @e[type=!player]")
    server.step(21)
    server.setup("?kill @e[type=!player]")


def prepare(context, fields, *, selectors=("@e[tag=subject]",), targets=False, events=False,
            kinds=(), before=(), after=(), extra=(), files=None):
    """Selectors run in order. 'before' and 'after' run once per turn, 'extra' once per selected entity."""
    copy = "data modify storage field:tmp r"
    sample = ["data modify storage field:tmp e set from entity @s",
              f"{copy} set value {{}}", f"{copy}.t set from storage field:log t",
              *(f"{copy}.{key} set from storage field:tmp e.{key}" for key in ("Tags", *fields))]
    if targets:
        sample += [f"execute on target run {copy}.target set from entity @s Tags",
                   f"execute on target run {copy}.aim set from entity @s Pos"]
    sample += [f'execute if entity @s[type={kind}] run {copy}.kind set value "{kind}"' for kind in kinds]
    sample += [*extra, "data modify storage field:log rows append from storage field:tmp r"]
    tick = ["execute store result storage field:log t int 1 run time query gametime", *before,
            *(f"execute as {selector} at @s run function field:sample" for selector in selectors), *after]
    # The line precedes this turn's packets on the same connection. The terminal sample sends none.
    gate = (['tellraw @a "field-turn"'] if events else []) + [
        "execute store result storage field:log frames int 1 run scoreboard players add #turn field 1",
        "function field:frame"]
    context.server.pack("field", {
        "function_tag:minecraft/tick.json": {"values": ["field:gate"]},
        "function:field/gate.mcfunction": "execute if data storage field:log running run function field:turn\n",
        "function:field/turn.mcfunction": "\n".join(gate) + "\n",
        "function:field/frame.mcfunction": "\n".join(tick) + "\n",
        "function:field/sample.mcfunction": "\n".join(sample) + "\n",
        **(files or {})})


def packets(context, rows, ticks=None):
    """Keep event order within each turn. Discard the console's say messages and random sound seeds."""
    if not hasattr(context, "event_tables"):
        context.event_tables = context.reports.names("entity_type"), context.reports.names("sound_event")
    kinds, sounds = context.event_tables
    t, result = 0, []
    for way, name, p in rows:
        if way != "rx":
            continue
        if name == "system_chat":
            if MARK in str(simple(p.get("content"))):
                t += 1
            continue
        if name in ("sound_effect", "entity_sound_effect"):
            value = {"sound": told(p, name, sounds), **{k: p[k] for k in ("entityId", "x", "y", "z", "volume", "pitch") if k in p}}
        elif name == "spawn_entity":
            value = {k: p[k] for k in ("entityId", "x", "y", "z")}
            value["kind"] = kinds[p["type"]]
        elif name in ("entity_status", "entity_metadata", "animation", "hurt_animation", "entity_destroy",
                      "entity_effect", "remove_entity_effect", "entity_equipment", "collect", "damage_event",
                      "update_health", "explosion", "world_event", "set_passengers"):
            value = simple(p)
        else:
            continue
        result.append([t, name, value])
    if ticks is not None and ticks != t:
        raise ProbeError(f"client saw {t} turn boundaries, expected {ticks}")
    return result


def read_log(server, saved):
    if saved and server.kind == "official":
        server.answers(["save-all flush"])
        path = server.world / server.version.path("command_storage").format(namespace="field")
        if not path.is_file():
            raise ProbeError("missing field storage")
        return nbt.read(path)["data"]["contents"].get("log", {})
    return data(server, "storage field:log")


def measure(context, ticks, *, viewers=(), actions=None, saved=True, subject=False, until=None, stride=1):
    """Actions act after the indicated number of ticks. The last sample has t=ticks.
    With until, stop at the first matching batch of packets or the deadline. Keep the whole course.
    """
    s = context.server
    for client in viewers:
        client.rows()
    if not getattr(context, "clock_ready", False):
        s.setup("scoreboard objectives add field dummy")
        context.clock_ready = True
    s.setup("scoreboard players set #turn field 0")
    start = s.game_time()
    s.setup("?data modify storage field:log rows set value []", "?data modify storage field:log frames set value 0",
            "data modify storage field:log running set value 1b")
    done = 0
    received = {client.name: [] for client in viewers}
    triggered = False
    try:
        for when, commands in sorted((actions or {}).items()):
            if not done <= when < ticks:
                raise ValueError("action outside observation")
            if when > done:
                s.step(when - done)
            if callable(commands):
                commands()
            else:
                s.setup(*commands)
            done = when
        if until is None:
            s.step(ticks - done)
        else:
            while done < ticks:
                count = min(stride, ticks - done)
                s.step(count)
                done += count
                batch = []
                for client in viewers:
                    messages = client.rows()
                    received[client.name].extend(messages)
                    batch.extend(packets(context, messages, count))
                if until(batch):
                    triggered = True
                    ticks = done
                    break
    finally:
        s.setup("data remove storage field:log running")
    s.setup("function field:frame")
    log = read_log(s, saved)
    if log.get("t") != start + ticks or log.get("frames") != ticks or not isinstance(log.get("rows"), list):
        raise ProbeError("incomplete field log or unexpected clock advance")
    rows = log["rows"]
    for row in rows:
        row["t"] -= start
    if subject and not any("subject" in row.get("Tags", ()) and "player" not in row["Tags"] for row in rows):
        raise ProbeError("no subject observed")
    result = {"ticks": ticks, "rows": rows}
    if until is not None:
        result["triggered"] = triggered
    for client in viewers:
        result[client.name] = packets(context, received[client.name] if until else client.rows(), ticks)
    return result


def interact(client, target):
    """The point click then the plain use, as in Stage.interact. Leave both clients' packets unread."""
    client.send("use_entity", target=target, mouse=2, x=0.0, y=0.5, z=0.0, hand=0, sneaking=False)
    client.send("use_entity", target=target, mouse=0, hand=0, sneaking=False)
    client.request(op="settle")


def with_sequences(context, name, trial):
    """Do not lose the scene when saved cursors are unavailable, or read a previous trial's cursors."""
    observed = False

    def run():
        nonlocal observed
        value = trial()
        observed = True
        return value

    context.case(name, run)
    if observed:
        context.case(name + " streams", lambda: sequences(context))


def sequences(context):
    """Which named streams actually ran after random reset *, including an empty selection."""
    s = context.server
    if s.kind != "official":
        from . import Unsupported
        raise Unsupported("the saved named sequence states need an official world")
    path = s.world / context.version.path("random_sequences")
    if not path.is_file():
        raise ProbeError("missing random sequences")
    streams = nbt.read(path)["data"].get("sequences", {})
    result = {}
    for name, state in streams.items():
        if not re.fullmatch(r"[a-z0-9_.-]+:[a-z0-9_./-]+", name):
            raise ProbeError("invalid sequence name")
        s.setup(f"execute store result storage field:draw n int 1 run random value 1..1000000000 {name}")
        result[name] = {"source": state["source"], "next": data(s, "storage field:draw n")}
    return result
