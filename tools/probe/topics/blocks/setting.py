# SPDX-License-Identifier: AGPL-3.0-only
from probekit.placing import at, cell, changed_cells

def run(context):
    """The first state of the cell after `/setblock`, and the command's answer."""
    server, settings = context.server, context.data["defaults"]
    states = context.reports.states()
    blocks = sorted({state.split("[")[0] for state in states.values()} - set(settings["excluded"]))
    server.setup(f"tick rate {settings['tick_rate']}")
    client = server.join("alice")
    server.setup("gamemode spectator alice", "tp alice 8.5 -36 12.5")
    x, y, z = at((0, 0, 0))
    clear = [f"?fill {x - 2} {y - 2} {z - 3} {x + 2} {y + 2} {z + 2} air", "?kill @e[type=!player]"]

    def put(block, scene):
        server.setup(*clear, *clear, *("setblock {} {} {} {}".format(*at(cell(place)), state.replace("$own", block)) for place, state in scene.items()))
        client.rows()
        answer = server.ask(f"setblock {x} {y} {z} {block}")
        first = {}
        for place, state in changed_cells(client.rows(), states):
            first.setdefault(place, state)
        return {"answer": answer[0].split(" at ")[0] if answer else None, "state": first.get((0, 0, 0)),
                "others": {" ".join(map(str, place)): state for place, state in sorted(first.items()) if place != (0, 0, 0)}}

    for name, scene in settings["scenes"].items():
        for block in blocks:
            context.case(f"{block} {name}", lambda: put(block, scene))
