# SPDX-License-Identifier: AGPL-3.0-only
"""A teleported destination may get a temporary ticket. Walk beyond it before judging
fresh columns. Compare received chunk coordinates with loaded tests and the age of an item
in a previously forced chunk. Delivery without aging is distinct from simulation. Check
the rule itself after a hardcore death before overriding it.
"""
from probekit.views import BODY, GROUND, View, check

CHUNKS = {"map_chunk", "level_chunk_with_light", "unload_chunk", "update_view_position"}
KEEP = BODY | CHUNKS | {"position", "respawn", "game_state_change"}


def run(context):
    server, view = context.server, View(context)
    client = server.join("alice", want=CHUNKS)
    server.setup("tick rate 100", "gamemode spectator alice")

    def visit(base, rule):
        if rule is not None:
            server.setup(f"gamerule spectatorsGenerateChunks {rule}")
        x = base + 128
        server.load(x, 0, x, 0)
        server.setup(f'summon item {x}.5 -60 0.5 {{NoGravity:1b,PickupDelay:32767s,Item:{{id:"minecraft:stick",count:1}}}}',
                     f"forceload remove {x} 0", f"tp alice {base}.5 -58 0.5")
        server.step(2)
        client.look(-90, 0)
        server.step(400)
        tests = ["gamerule spectatorsGenerateChunks", f"execute if loaded {x} -60 0",
                 f"execute if loaded {x + 96} -60 0", "execute as @e[type=item] run data get entity @s Age"]

        def state():
            return {"packets": view.read(client, KEEP), **check(server, *tests, "data get entity alice Pos")}

        result = [state()]
        for i in range(1, 29):
            client.send("position", x=base + 8 * i + .5, y=-58, z=.5, flags={**GROUND, "onGround": False})
            server.step()
            result.append([i, view.read(client, KEEP)])
            if i == 16:
                server.step(30)
                result.append(state())
                server.load(x, 0, x, 0)
                server.step(20)
                result.append(state())
        server.step(40)
        result.append(state())
        server.setup(f"forceload remove {x} 0", "?kill @e[type=item]")
        return result

    for i, rule in enumerate(("false", "true")):
        context.case(f"rule {rule}", lambda: visit(2000 + 1000 * i, rule))
    server.setup("gamemode survival alice", "kill alice")
    server.step(3)
    client.send("client_command", actionId="perform_respawn")
    server.step(5)
    context.case("after hardcore death", lambda: visit(4000, None))
    context.case("re-enable after death", lambda: visit(5000, "true"))
