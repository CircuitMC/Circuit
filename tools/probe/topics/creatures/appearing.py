# SPDX-License-Identifier: AGPL-3.0-only
"""Every kind of entity is summoned alone, watched for 12 ticks, killed by a command and watched for 22 more.

A row is [tick, packet, contents]. The numbers of entities count from the summoned one, and what depends on chance or on
the way it walks (rotations, velocities, moves) is named without its values. The settings of an entity are listed as
{number: value}, the attributes only when they are not told right at the start.
"""
from probekit.client import simple
from probekit.stage import FLOOR, Stage

MOVES = {"rel_entity_move", "entity_move_look", "entity_look", "entity_teleport", "entity_head_rotation", "entity_velocity", "sync_entity_position", "move_minecart"}
ABOUT = ("entityId", "entity_id", "collectedEntityId", "sourceTypeId")
PLAYERS = {"player"}


def run(context):
    server = context.server
    stage = Stage(context, "alice")
    alice = stage.players["alice"]
    kinds, sounds = context.reports.names("entity_type"), context.reports.names("sound_event")
    server.setup("gamemode creative alice")

    def watch(ticks):
        rows = []
        for tick in range(ticks):
            server.step(1)
            for way, packet, params in alice.rows():
                if way == "rx" and packet not in ("set_time", "time_update"):
                    rows.append((tick, packet, params))
        return rows

    def tidy(rows, first):
        result, moved = [], set()
        for tick, packet, params in rows:
            if packet == "spawn_entity":
                result.append([tick, "appears", kinds[params["type"]], params["entityId"] - first, simple(params.get("objectData"))])
            elif packet == "entity_destroy":
                result.append([tick, "leaves", [one - first for one in params["entityIds"]]])
            elif packet in MOVES:
                if (packet, params.get("entityId")) not in moved:
                    moved.add((packet, params.get("entityId")))
                    result.append([tick, packet])
            elif packet == "entity_metadata":
                result.append([tick, "settings", params["entityId"] - first, {str(one["key"]): simple(one.get("value")) for one in params["metadata"]}])
            elif packet == "entity_update_attributes":
                result.append([tick, "attributes", params["entityId"] - first, len(params["properties"])])
            elif packet in ("sound_effect", "entity_sound_effect"):
                number = params["sound"].get("soundId") if isinstance(params["sound"], dict) else params["sound"]
                result.append([tick, "sound", sounds.get(number, "?")])
            elif packet == "system_chat":
                continue
            else:
                about = next((params[key] - first for key in ABOUT if isinstance(params.get(key), int)), None)
                rest = {key: simple(value) for key, value in params.items() if key in ("entityStatus", "animation", "effectId", "amplifier", "duration", "passengers", "equipments", "type")}
                result.append([tick, packet, about, rest])
        return result

    def one(kind, data):
        stage.clear((0, 0), radius=12)
        server.setup("gamemode creative alice")
        server.step(2)
        alice.rows()
        answer = server.ask(f"summon {kind} 5.5 {FLOOR} 5.5{data}")
        born = watch(12)
        count = server.ask(f"execute if entity @e[type={kind}]")
        killed = server.ask(f"kill @e[type={kind}]")
        gone = watch(22)
        ids = [params["entityId"] for _, packet, params in born if packet == "spawn_entity"]
        first = ids[0] if ids else 0
        return {"summon": answer, "there": count, "seen": tidy(born, first), "kill": killed, "after": tidy(gone, first)}

    for kind in sorted(set(kinds.values()) - PLAYERS):
        context.case(kind, lambda: one(kind, ""))
