# SPDX-License-Identifier: AGPL-3.0-only
"""Compare the witness with the local actor for the same activation. A remote action
without a chunk indicates distance-based delivery. A sound without the action separates
the two audiences. Entry without a replay distinguishes events from persistent state.
The 0.01 and exact tie trials separate strict and inclusive cutoffs.
"""
from probekit.views import BLOCK, WINDOW, View, window

COLUMNS = {"map_chunk", "level_chunk_with_light", "unload_chunk", "update_view_position"}


def run(context):
    server, view = context.server, View(context)
    actor = server.join("alice")
    witness = server.join("bob", want=COLUMNS)
    server.setup("tick rate 100", "tp alice 0.5 -60 2.5", "gamemode spectator bob")
    server.step(4)

    def read():
        return view.both((actor, witness), COLUMNS | BLOCK | WINDOW)

    def event(block, distance):
        server.setup("?fill -1 -60 0 2 -60 0 air", f"setblock 0 -60 0 {block}",
                     f"tp bob {.5 - distance:.2f} -59.5 0.5")
        server.step(2)
        witness.look(-90, 0)
        server.step(12)
        result = {"columns": read()}
        if block == "chest":
            actor.use_on(0, -60, 0)
            result["open"] = read()
            menu = window(result["open"]["alice"])
        else:
            server.setup("setblock -1 -60 0 redstone_block")
        for phase in ("activate", "enter", "release"):
            if phase == "enter":
                server.setup("tp bob 3.5 -59.5 0.5")
                witness.look(90, 0)
            if phase == "release":
                if block == "chest":
                    actor.close(menu)
                else:
                    server.setup("setblock -1 -60 0 air")
            result[phase] = []
            for _ in range(5):
                server.step()
                result[phase].append(read())
        return result

    for block in ("chest", "note_block", "piston[facing=east]"):
        for distance in ((47.99, 48) if block == "note_block" else ()) + (63.99, 64):
            context.case(f"{block} at {distance}", lambda: event(block, distance))
