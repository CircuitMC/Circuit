# SPDX-License-Identifier: AGPL-3.0-only
"""Eight new players per phase on seed zero sample spawn search inside a shrinking border.
Compare the envelope before and after shrinkage. A fixed landing, a clamped landing and a
different portal imply different destination searches. Match damage to the measured size,
including the size on reopening a world mid-shrink. Wall time advances even under freeze.
"""
from probekit.scene import load
from probekit.views import BODY, View, check

BORDER = {"initialize_world_border", "initialize_border", "world_border", "world_border_center", "world_border_lerp_size",
          "world_border_size", "set_border_center", "set_border_size", "set_border_lerp_size"}
KEEP = BODY | BORDER | {"position", "respawn", "game_state_change"}


def run(context):
    server, view = context.server, View(context)
    server.setup("gamerule spawnRadius 6", "setworldspawn 24 -60 0", "worldborder center 20.5 0.5",
                 "worldborder set 48", "worldborder damage buffer 0", "worldborder damage amount 0.5")

    def land(i):
        client = server.join(f"visitor{i}")
        server.step(3)
        result = [view.read(client, KEEP), check(server, f"data get entity visitor{i} Pos", "worldborder get")]
        client.quit()
        return result

    def crossing(index):
        name = f"traveler{index}"
        client = server.join(name)
        server.setup(f"gamemode creative {name}", f"execute in the_nether run tp {name} 4.5 100 0.5")
        server.step(8)
        load(server, "the_nether", 0, 0)
        server.setup("execute in the_nether run fill 3 99 0 6 103 0 obsidian",
                     "execute in the_nether run fill 4 100 0 5 102 0 air",
                     "execute in the_nether run setblock 4 100 0 fire", f"execute in the_nether run tp {name} 4.5 100 0.5")
        events = []
        for tick in range(1, 21):
            server.step()
            if rows := view.read(client, KEEP):
                events.append([tick, rows])
        state = check(server, f"data get entity {name} Pos", f"data get entity {name} Dimension", "worldborder get")
        client.quit()
        return [events, state]

    def watch():
        result = []
        for tick in range(1, 31):
            server.step()
            result.append([tick, view.read(alice, KEEP), check(server, "worldborder get", "data get entity alice Health")])
        return result

    server.setup("tick rate 100")
    context.case("wide portal", lambda: crossing(0))
    for i in range(8):
        context.case(f"wide spawn {i}", lambda: land(i))
    alice = server.join("alice")
    server.setup("tp alice 32.5 -60 0.5", "worldborder set 12 12")
    context.case("moving edge", watch)
    server.stop()
    server.start()
    server.freeze()
    alice = server.join("alice")
    server.setup("tick rate 100")
    context.case("resumed edge", watch)
    # Finish any remaining wall-clock interpolation so the last eight arrivals share a size.
    context.case("finish shrink", lambda: [server.ask("worldborder set 12"), server.ask("worldborder get")])
    context.case("outside", watch)
    context.case("narrow portal", lambda: crossing(1))
    for i in range(8, 16):
        context.case(f"narrow spawn {i}", lambda: land(i))
