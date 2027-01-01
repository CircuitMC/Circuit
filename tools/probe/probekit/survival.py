# SPDX-License-Identifier: AGPL-3.0-only
"""Shared observations for survival probes. Player turns continue during /tick freeze."""
import json
import re

from . import ProbeError, snbt
from .clicking import told
from .client import simple
from .server import REFUSED

# Keep the order within each connection. Never infer order across two connections.
EVENTS = {
    "entity_metadata", "entity_equipment", "entity_status", "entity_velocity", "damage_event",
    "hurt_animation", "death_combat_event", "entity_effect", "remove_entity_effect", "animation",
    "update_health", "experience", "collect", "set_cooldown", "position", "respawn", "abilities",
    "game_state_change", "system_chat", "action_bar", "world_event", "entity_destroy", "spawn_entity",
    "explosion", "entity_teleport", "sync_entity_position", "rel_entity_move", "entity_move_look",
    "spawn_entity_experience_orb", "sound_effect", "entity_sound_effect", "attach_entity",
}


def checked(lines):
    if any(REFUSED in line or line.startswith(("Unknown or incomplete", "Incorrect argument")) for line in lines):
        raise ProbeError(" | ".join(lines)[:300])
    return lines


def value(lines, optional=False):
    """Read just the answer. Death and join announcements can share a console batch with it."""
    for line in checked(lines):
        if "has the following " in line:
            try:
                result = snbt.answer([line])
            except (ValueError, IndexError) as error:
                raise ProbeError(f"incomplete data answer: {line[:120]}") from error
            if result is not None:
                return result
    if optional and any(line.startswith(("Found no elements", "No entity was found", "No player was found"))
                        for line in lines):
        return None
    raise ProbeError(f"no data answer: {lines!r}"[:300])


def passed(lines):
    for line in checked(lines):
        if line.startswith("Test passed"):
            return True
        if line.startswith("Test failed"):
            return False
    raise ProbeError(f"no test answer: {lines!r}"[:300])


def score(lines):
    for line in checked(lines):
        if match := re.search(r" has (-?\d+) \[", line):
            return int(match[1])
    raise ProbeError(f"no score: {lines!r}"[:300])


def enchant(version, kind, level):
    entry = f'"minecraft:{kind}":{level}'
    if version.form("enchantments") == "levels":
        entry = "levels:{" + entry + "}"
    return "enchantments={" + entry + "}"


def move(x, y, z, ground=False, wall=False):
    return ["position", {"x": x, "y": y, "z": z, "flags": {"onGround": ground, "hasHorizontalCollision": wall}}]


def action(client, what):
    return ["entity_action", {"entityId": client.entity, "actionId": what, "jumpBoost": 0}]


def dig(status=5):
    return ["block_dig", {"status": status, "location": {"x": 0, "y": 0, "z": 0}, "face": 0, "sequence": 0}]


def use(client, hand=0, pitch=0, yaw=0):
    client.sequence += 1
    return ["use_item", {"hand": hand, "sequence": client.sequence, "rotation": {"x": yaw, "y": pitch}}]


def full(name, first=0):
    return [f"item replace entity {name} container.{slot} with stone 64" for slot in range(first, 36)]


def respawn(client):
    client.send("client_command", actionId="perform_respawn")
    client.rows()
    if client.server.version.can("player_loaded_packet"):
        client.send("player_loaded")
    client.server.step(3)


def restart(server):
    """Reuse this run's directory. A Circuit operator is a client of the old process."""
    server.stop()
    server.operator = None
    server.start()
    server.freeze()


class Trial:
    def __init__(self, context, *names, rate=40):
        self.server, self.version = context.server, context.version
        self.kinds = context.reports.names("entity_type")
        self.sounds = context.reports.names("sound_event")
        self.items = context.reports.names("item")
        self.effects = context.reports.names("mob_effect")
        self.server.setup(f"tick rate {rate}", "scoreboard objectives add turns minecraft.custom:minecraft.play_time")
        self.players = {name: self.server.join(name) for name in names}
        if "watch" in names:
            self.server.setup("gamemode spectator watch", "tp watch 5.5 -57 6.5")
        self.server.step(5)

    def fields(self, fields, optional):
        # Where equipment is split out, Inventory alone loses the offhand as well as armor.
        if self.version.can("equipment_field") and "Inventory" in fields and "equipment" not in fields:
            return (*fields, "equipment"), (*optional, "equipment")
        return fields, optional

    def data(self, name, fields, optional=()):
        """Player fields individually, since a complete player record may not be available."""
        fields, optional = self.fields(fields, optional)
        answers = self.server.answers([f"data get entity {name} {key}" for key in fields], asking=True)
        return {key: value(lines, key in optional) for key, lines in zip(fields, answers, strict=True)}

    def entities(self, kind, fields, dimension="overworld"):
        """One reply per entity, in selection order. A failed selector has no data rows."""
        return self.snapshot({kind: fields}, dimension)[kind]

    def snapshot(self, groups, dimension="overworld", mark=None):
        commands = [f"execute in minecraft:{dimension} as @e[type={kind},distance=0..] run data get entity @s"
                    for kind in groups]
        if mark is not None:
            commands.append(f"say trial-{mark}-end")
        answers = self.server.answers(commands, asking=True)
        return {kind: self.records(lines, fields) for (kind, fields), lines in zip(groups.items(), answers)}

    @staticmethod
    def records(lines, fields):
        result = []
        for line in checked(lines):
            if "entity data: " in line:
                entity = value([line])
                result.append({key: entity[key] for key in fields if key in entity})
        return result

    def drops(self):
        return self.entities("item", ("Item", "Pos", "Motion", "Age", "PickupDelay"))

    def events(self, *names, extra=()):
        return {name: self.packets(self.players[name].rows(), extra) for name in names or self.players}

    def slots(self, data):
        """Resolve nested stacks as well as the one in the outer slot."""
        if isinstance(data, list):
            return [self.slots(v) for v in data]
        if not isinstance(data, dict):
            return data
        named = {k: self.slots(v) for k, v in data.items()}
        if "itemId" in named and "itemCount" in named:
            named["itemId"] = self.items[named["itemId"]]
        return named

    def packets(self, rows, extra=()):
        result = []
        for way, packet, params in rows:
            if way != "rx" or packet not in EVENTS and packet not in extra:
                continue
            if packet in ("sound_effect", "entity_sound_effect"):
                where = {k: params[k] for k in ("entityId", "x", "y", "z") if k in params}
                result.append([packet, {"sound": told(params, packet, self.sounds), **where}])
                continue
            if packet == "spawn_entity":
                params = {**params, "type": self.kinds[params["type"]]}
            if packet in ("entity_effect", "remove_entity_effect") and "effectId" in params:
                params = {**params, "effectId": self.effects[params["effectId"]]}
            params = simple(params)
            if packet in ("window_items", "set_slot", "entity_equipment", "set_cursor_item",
                          "set_player_inventory", "entity_metadata"):
                params = self.slots(params)
            result.append([packet, params])
        return result

    def clock(self, player="alice"):
        return score(self.server.ask(f"scoreboard players get {player} turns"))

    def turns(self, count, player="alice"):
        """Wait for at least this many player turns with or without a running world."""
        start = self.clock(player)
        for _ in range(count * 3 + 10):
            now = self.clock(player)
            if now - start >= count:
                return now - start
        raise ProbeError(f"{player}'s clock stopped")

    def course(self, inputs, fields, player="alice", optional=(), extra=(), scores=()):
        """One console batch per input. Label observations by the measured player clock.

        Calling Client.rows in this loop would itself advance several player turns. Instead
        divide the packet stream afterwards at the console's chat messages. A slow batch
        or a skipped turn is visible in the clock column and must not be interpolated.
        """
        fields, optional = self.fields(fields, optional)
        self.events()
        client = self.players[player]
        start = self.clock(player)
        rows = []
        for index, packets in enumerate(inputs):
            if packets:
                client.batch(*packets)
            commands = [f"scoreboard players get {player} turns",
                        *(f"data get entity {player} {key}" for key in fields),
                        *(f"scoreboard players get {player} {key}" for key in scores), f"say trial-{index}-end"]
            answers = self.server.answers(commands, asking=True)
            state = {key: value(lines, key in optional) for key, lines in zip(fields, answers[1:1 + len(fields)], strict=True)}
            state.update({key: score(lines) for key, lines in zip(scores, answers[1 + len(fields):-1], strict=True)})
            rows.append({"turn": score(answers[0]) - start, "sent": packets, **state})
        return self.timeline(rows, extra=extra)

    def timeline(self, rows, *names, extra=()):
        tail = {}
        for name in names or self.players:
            viewer = self.players[name]
            at, group = 0, []
            for row in viewer.rows():
                if row[0] == "rx" and f"trial-{at}-end" in json.dumps(row[2]):
                    rows[at][name] = self.packets(group, extra)
                    at, group = at + 1, []
                else:
                    group.append(row)
            if at != len(rows):
                raise ProbeError(f"{name} saw {at} of {len(rows)} turn boundaries")
            tail[name] = self.packets(group, extra)
        return {"turns": rows, "later": tail}
