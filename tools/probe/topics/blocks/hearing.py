# SPDX-License-Identifier: AGPL-3.0-only
from probekit.clicking import HEARD, PLAYER, TARGET, WITNESS, told
from probekit.placing import FACES, STEPS, at, cell, changed_cells


def run(context):
    """What the player and a spectator hear when a block is put down, powered, pressed or trodden on."""
    server, settings, reports = context.server, context.data["defaults"], context.reports
    states, sounds = reports.states(), reports.names("sound_event")
    items = sorted(reports.names("item").values())
    blocks = sorted({state.split("[")[0] for state in states.values()})
    x, y, z = TARGET
    server.setup(f"tick rate {settings['tick_rate']}", f"setblock {x} {y - 1} {z + 3} stone")
    client = server.join(PLAYER)
    server.setup(f"tp {PLAYER} {x + .5} {y} {z + 3.5} 180 30")
    client.look(180, 30)
    witness = server.join(WITNESS)
    server.setup(f"gamemode spectator {WITNESS}", f"tp {WITNESS} {x + .5} {y + 1} {z + 5.5} 180 30")

    def heard():
        """What both heard since the last call, and the cells that changed."""
        rows, others = client.rows(), witness.rows()
        lines = [sorted(told(params, packet, sounds) for kind, packet, params in found if kind == "rx" and packet in HEARD)
                 for found in (rows, others)]
        return {"heard": lines[0], "witness": lines[1]}, dict(changed_cells(rows, states))

    def clear():
        fill = f"?fill {x - 2} {y - 2} {z - 2} {x + 2} {y + 2} {z + 2} air"
        server.setup(fill, "?kill @e[type=!player]", fill, "?kill @e[type=!player]")

    def put(item):
        for number, scene in enumerate(settings["scenes"]):
            cells = [(cell(place), state) for place, state in scene["cells"].items()]
            if not {state for _, state in cells} <= set(blocks):
                continue
            clear()
            server.setup(*("?setblock {} {} {} {}".format(*at(place), state) for place, state in sorted(cells, key=lambda c: c[0][1])),
                         f"?clear {PLAYER}", f"item replace entity {PLAYER} hotbar.0 with {item}")
            heard()
            face = scene["face"]
            client.use_on(*at(cell(scene["click"])), face=FACES.index(face), cursor=tuple(.5 + step / 2 for step in STEPS[face]))
            found, changed = heard()
            # A refused click is answered with the cells as they are.
            if changed.get((0, 0, 0), "air").split("[")[0] not in ("air", "water"):
                return {"scene": number, "state": changed[0, 0, 0], **found}
        return {"scene": None}

    def steps(state, *commands, click=False):
        clear()
        server.setup(f"setblock {x} {y - 1} {z} stone", f"setblock {x} {y} {z} {state}")
        heard()
        out = []
        if click:
            client.use_on(x, y, z, face=1, cursor=(.5, .1, .5))
            out.append(heard()[0])
        for command in commands:
            if command:
                server.setup(command)
            else:
                server.sprint(settings["rest_ticks"])
            out.append(heard()[0])
        return out

    server.setup(f"gamemode survival {PLAYER}")
    for item in items:
        if settings["blocks"].get(item, item) in blocks:
            context.case(f"put {item}", lambda: put(item))
    for block in blocks:
        if block.endswith(tuple(settings["opened"])):
            power = f"{x} {y} {z + 1}"
            context.case(f"power {block}", lambda: steps(block, f"setblock {power} redstone_block", f"setblock {power} air"))
        elif block.endswith(tuple(settings["pressed"])):
            context.case(f"press {block}", lambda: steps(f"{block}[face=floor]", "", click=True))
        elif block.endswith(tuple(settings["trodden"])):
            context.case(f"tread {block}", lambda: steps(
                block, f"summon armor_stand {x + .5} {y + .1} {z + .5}", "kill @e[type=armor_stand]", ""))
