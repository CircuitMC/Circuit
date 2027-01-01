# SPDX-License-Identifier: AGPL-3.0-only
"""A removal while the destination column is still sent identifies entity culling.
Compare both directions across 32, including the exact tie, at three server percentages.
An immediate change on a settings packet is a stationary refresh. A delayed change on
the next move means the old subscription survived. The fourth run raises the server
limit to four so a requested radius of four can take effect. Keep column traffic as a control.
"""
from probekit.scene import BODY, View, wire

COLUMNS = {"map_chunk", "level_chunk_with_light", "unload_chunk", "update_view_position", "update_view_distance"}
TRACK = BODY | COLUMNS | {"rel_entity_move", "entity_move_look", "entity_teleport", "sync_entity_position"}


def run(context):
    server, view = context.server, View(context)

    def tracking(kind):
        server.setup("?kill @e[type=!player]", "tp bob 0.5 -60 8.5")
        server.step(4)
        view.read(observer, TRACK)
        target = "bob"
        if kind != "player":
            target = "@e[tag=tracked,limit=1]"
            fuse = ",fuse:32000" if kind == "tnt" else ""
            server.setup(f'summon {kind} 4.5 -59 0.5 {{Tags:["tracked"],NoAI:1b,NoGravity:1b{fuse}}}')
        server.step(2)
        result = [view.read(observer, TRACK)]
        for distance in (24, 31.99, 32, 32.01, 33, 32.01, 32, 31.99, 24, 32.01):
            server.setup(f"tp {target} {distance + .5:.2f} -59 0.5")
            server.step(2)
            result.append([distance, server.ask(f"data get entity {target} Pos"), view.read(observer, TRACK)])
        for radius in (4, 2):
            wire(observer, "client_information", b"\x05en_us" + bytes([radius, 0, 1, 127, 1, 0, 1, 0]))
            for tick in range(3):
                server.step()
                result.append(["resize", radius, tick, view.read(observer, TRACK)])
            server.setup(f"tp {target} {32.52 if radius == 4 else 32.51} -59 0.5")
            server.step(2)
            result.append(["move", radius, view.read(observer, TRACK)])
        return result

    for limit, percent in ((2, 100), (2, 99), (2, 101), (4, 100)):
        if (limit, percent) != (2, 100):
            server.stop()
            server.settings["properties"].update({"entity-broadcast-range-percentage": percent, "view-distance": limit})
            server.start()
            server.freeze()
        observer = server.join("alice", want=COLUMNS)
        server.join("bob")
        server.setup("tick rate 100", "gamemode creative @a", "tp alice 0.5 -60 0.5")
        wire(observer, "client_information", b"\x05en_us" + bytes([2, 0, 1, 127, 1, 0, 1, 0]))
        server.step(10)
        title = f"server {limit} at {percent}%"
        context.case(f"{title} initial columns", lambda: view.read(observer, TRACK))
        for kind in ("player", "cow", "oak_boat", "arrow", "tnt"):
            context.case(f"{title} {kind}", lambda: tracking(kind))
