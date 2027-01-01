# SPDX-License-Identifier: AGPL-3.0-only
"""Shared readouts for player scenes. Keep the order of packets and of components within a stack."""
from . import ProbeError
from .clicking import HEARD, told
from .placing import TARGET, changed_cells

WINDOW = {"open_window", "close_window", "window_items", "set_slot", "set_player_inventory", "set_cursor_item",
          "craft_progress_bar", "craft_recipe_response", "place_ghost_recipe", "experience"}
CHAT = {"system_chat", "profileless_chat", "disguised_chat", "player_chat", "action_bar"}
BLOCK = {"block_change", "multi_block_change", "tile_entity_data", "block_entity_data", *HEARD}
BODY = {"spawn_entity", "entity_destroy", "entity_metadata", "entity_equipment", "animation", "entity_status",
        "damage_event", "entity_effect", "remove_entity_effect", "collect", "update_health", "death_combat_event"}
GROUND = {"onGround": True, "hasHorizontalCollision": False}


def varint(value):
    if not 0 <= value < 1 << 31:
        raise ProbeError(f"invalid packet field {value}")
    return bytes([value]) if value < 128 else bytes([128 | value & 127]) + varint(value >> 7)


def wire(client, name, fields):
    """Use the recorded packet layout for actions without a scripted client method."""
    packet = client.server.version.name("play_input", name)
    client.request(op="raw", hex=(varint(packet) + fields).hex())


def template(version, size, palette, blocks):
    return {"DataVersion": version.data_version, "size": size, "palette": palette, "blocks": blocks, "entities": []}


def player_slots(name, stacks):
    return [f"item replace entity {name} container.{index} with {stack}" for index, stack in enumerate(stacks)]


def check(server, *commands):
    """Keep the original replies, including negative answers and missing paths."""
    return dict(zip(commands, server.answers(commands, asking=True), strict=True))


def inventory(server, *players):
    drops = "execute as @e[type=item] run data get entity @s Item"
    held = [f"data get entity {who} Inventory" for who in players]
    # Without drops the command is silent, and Circuit's silence counts as a refusal.
    if server.ask("execute if entity @e[type=item]") == ["Test failed"]:
        return check(server, *held) | {drops: []}
    return check(server, *held, drops)


def window(rows):
    for packet, data in rows:
        if packet == "open_window":
            return data["windowId"]
    raise ProbeError("the expected window did not open")


class View:
    def __init__(self, context):
        self.reports = context.reports
        self.tables = {}
        self.state = {}

    def names(self, registry):
        if registry not in self.tables:
            self.tables[registry] = self.reports.names(registry)
        return self.tables[registry]

    def named(self, value):
        if isinstance(value, list):
            return [self.named(item) for item in value]
        if not isinstance(value, dict):
            return value
        result = {k: self.named(v) for k, v in value.items()}
        if "itemId" in value and "itemCount" in value:
            result["itemId"] = self.names("item")[value["itemId"]]
        return result

    def read(self, client, keep):
        result = []
        for way, packet, data in client.rows():
            if way != "rx":
                continue
            if packet in ("window_items", "set_slot") and "stateId" in data:
                self.state[client, data["windowId"]] = data["stateId"]
            if packet not in keep:
                continue
            if packet in ("block_change", "multi_block_change"):
                cells = changed_cells([(way, packet, data)], self.reports.states())
                data = [[*[a + b for a, b in zip(TARGET, offset)], state] for offset, state in cells]
            elif packet in ("sound_effect", "entity_sound_effect"):
                data = {**data, "heard": told(data, packet, self.names("sound_event"))}
                data.pop("seed", None)
            elif packet == "spawn_entity":
                data = {**data, "type": self.names("entity_type")[data["type"]]}
            elif packet == "open_window":
                data = {**data, "inventoryType": self.names("menu")[data["inventoryType"]]}
            elif packet in ("map_chunk", "level_chunk_with_light"):
                data = {key: value for key, value in data.items() if key in
                        ("x", "z", "chunkX", "chunkZ", "blockEntities", "block_entities")}
            result.append([packet, self.named(data)])
        return result

    def both(self, clients, keep):
        return {client.name: self.read(client, keep) for client in clients}

    def click(self, client, number, slot, button=0, mode=0, keep=WINDOW):
        client.click(number, slot, button, mode, state=self.state.get((client, number), 0))
        return self.read(client, keep)
