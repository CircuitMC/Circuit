# SPDX-License-Identifier: AGPL-3.0-only
"""Eight attempts per pair on seed zero. A target id in the first observer's metadata
triggers entry. A link before its target spawns needs ordering support. A cleared link on
loss of the target differs from a retained id that resolves on return. Read the source's
metadata too, since actual loss of aggression can explain an apparent visibility change.
A timeout does not establish that a species has no target field.
"""
from probekit.scene import BODY, View, check


def run(context):
    server, view = context.server, View(context)
    first, late = server.join("alice"), server.join("bob")
    server.setup("tick rate 200", "gamemode spectator @a", "tp alice 2.5 -59 3.5", "time set 18000")
    server.step(4)

    def pair(source, target, x):
        server.setup("tp bob 160.5 -59 0.5", "?kill @e[type=!player]", "?fill -2 -60 -2 9 -57 2 air")
        server.step(22)
        if source == "guardian":
            server.setup("fill -2 -60 -2 9 -57 2 glass", "fill -1 -60 -1 8 -58 1 water")
        view.both((first, late), BODY)
        server.setup(f'summon {target} {x} -60 0.5 {{Tags:["prey"],NoAI:1b,Size:0,PersistenceRequired:1b}}')
        server.step(2)
        before = view.read(first, BODY)
        ids = [data["entityId"] for packet, data in before if packet == "spawn_entity" and data["type"] == target]
        server.setup(f'summon {source} 0.5 -60 0.5 {{Tags:["hunter"],PersistenceRequired:1b}}')
        events, start, hunters, moves = [], None, set(), []
        for tick in range(1, 151):
            if start is not None:
                age = tick - start
                if age == 1:
                    server.setup("tp bob 2.5 -59 3.5")
                    late.look(180, 0)
                elif age in (4, 7):
                    moves.append([tick, *server.ask(f"tp @e[tag=prey] {160.5 if age == 4 else x} -60 0.5")])
            server.step()
            rows = view.read(first, BODY)
            other = view.read(late, BODY) if start is not None else []
            for packet, data in rows:
                if packet == "spawn_entity" and data["type"] == source:
                    hunters.add(data["entityId"])
                if packet == "entity_metadata" and data["entityId"] in hunters and start is None:
                    if any(entry.get("value") in ids for entry in data["metadata"]):
                        start = tick
            if rows or other:
                events.append([tick, rows, other])
            if start is not None and tick >= start + 12:
                break
        return {"prey": before, "target tick": start, "moves": moves, "events": events,
                **check(server, "execute if entity @e[tag=prey]", "execute if entity @e[tag=hunter]")}

    for source, target, x in (("guardian", "squid", 6.5), ("frog", "slime", 3.5), ("wither", "cow", 6.5)):
        for i in range(8):
            context.case(f"{source} {i}", lambda: pair(source, target, x))
