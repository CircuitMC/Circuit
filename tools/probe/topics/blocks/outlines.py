# SPDX-License-Identifier: AGPL-3.0-only
"""What of a block a player's look meets.

The block stands before water, and a player fills a bottle at it along 16 by 16 parallel lines from above, from the south
and from the east. A bystander hears each bottle that fills at the place of the player, which names the line; the lines
that stay silent met the block. A row of hexadecimal digits gives one side: row by row from the lowest coordinate, the
first cell of a row in its highest bit. "top" has rows of z and cells of x, "south" rows of y and cells of x, "east" rows
of y and cells of z.

Every block is measured in the first yard in all its states. Some blocks stand off their middle by their place, so one
whose default state is not even is measured in the other yards too. A block of the same kind and properties whose default state looks the same as an
earlier one's is recorded as that one.
"""
from probekit.clicking import PLAYER, TARGET, WITNESS, told
from probekit.placing import cell, changed_cells

EYES = 1.62
# The servers keep the height at which they first met still water, so the lines at water under water come first: seen from
# above first, it would end below the two highest rows of the sides.
SIDES = {"south": (180.0, 0.0), "east": (90.0, 0.0), "top": (0.0, 90.0)}


def standing(side, i, j, origin):
    """The feet of a player whose look runs along line i of row j."""
    x, y, z = origin
    across, along, back = (i + .5) / 16, (j + .5) / 16, ((i & 1) + 2 * (j & 1)) / 8 + 1 / 16
    if side == "top":
        return x + across, y + 2 + back, z + along
    if side == "south":
        return x + across, y + along - EYES, z + 3 + back
    return x + 3 + back, y + along - EYES, z + across


def run(context):
    server, settings, reports = context.server, context.data["defaults"], context.reports
    numbers, sounds = reports.states(), reports.names("sound_event")
    strict = " strict" if server.version.can("strict_placement") else ""
    yards = [tuple(a + b for a, b in zip(TARGET, cell(text))) for text in settings["yards"]]
    server.setup(f"tick rate {settings['tick_rate']}", "tick freeze")
    client = server.join(PLAYER)
    witness = server.join(WITNESS)
    x, y, z = TARGET
    server.setup(f"gamemode creative {PLAYER}", f"gamemode spectator {WITNESS}", f"tp {WITNESS} {x + 2.5} {y + 6} {z + 2.5}",
                 f"clear {PLAYER}", f"item replace entity {PLAYER} hotbar.0 with glass_bottle 64")
    for x, y, z in yards:
        glass = [(x, y - 2, z), *((x + dx, y - 1, z + dz) for dx, dz in ((1, 0), (-1, 0), (0, 1), (0, -1)))]
        water = [(x, y - 1, z)]
        for dx, dz in ((0, -1), (-1, 0)):
            for dy in (0, 1):
                water.append((x + dx, y + dy, z + dz))
                glass += [(x + 2 * dx, y + dy, z + 2 * dz), (x + dx + dz, y + dy, z + dz + dx), (x + dx - dz, y + dy, z + dz - dx)]
        for place in dict.fromkeys(glass):
            server.setup("?setblock {} {} {} glass".format(*place))
        for place in water:
            server.setup("setblock {} {} {} water".format(*place))

    def measure(state, yard):
        x, y, z = yards[yard]
        server.setup(f"?setblock {x} {y} {z} air{strict}")
        client.rows()
        server.setup(f"?setblock {x} {y} {z} {state}{strict}", f"tp {PLAYER} {x + .5} {y + 2} {z + .5}")
        found = dict(changed_cells(client.rows(), numbers))
        own = tuple(a - b for a, b in zip(yards[yard], TARGET))
        if found.get(own) != state:
            return None
        witness.rows()
        packets, lines = [], {}
        def step(at):
            packets.append(["position", {"x": at[0], "y": at[1], "z": at[2],
                                         "flags": {"onGround": False, "hasHorizontalCollision": False}}])
        for side, (yaw, pitch) in SIDES.items():
            # Around the block, which may be a portal, and not through it.
            if side == "south":
                step((x + .5, y + 3, z + 3.5))
            if side == "top":
                step((x + 3.5, y + 3, z + .5))
            for j in range(16):
                for i in range(16):
                    at = standing(side, i, j, yards[yard])
                    heard = tuple(int(value * 8) for value in at)
                    assert heard not in lines
                    lines[heard] = side, i, j
                    client.sequence += 1
                    step(at)
                    packets.append(["use_item", {"hand": 0, "sequence": client.sequence, "rotation": {"x": yaw, "y": pitch}}])
        client.request(op="many", packets=packets)
        client.rows()
        rows = {side: [0xffff] * 16 for side in SIDES}
        for kind, packet, params in witness.rows():
            if kind != "rx" or packet != "sound_effect":
                continue
            place = params["x"], params["y"], params["z"]
            if told(params, packet, sounds).startswith("item.bottle.fill ") and place in lines:
                side, i, j = lines[place]
                rows[side][j] &= ~(0x8000 >> i)
        return ["".join(f"{row:04x}" for row in rows[side]) for side in SIDES]

    blocks = {}
    for state in numbers.values():
        name, _, properties = state.partition("[")
        if name in settings["left_out"] or "waterlogged=true" in properties:
            continue
        values = dict(pair.split("=") for pair in properties.rstrip("]").split(",") if pair)
        key = tuple(value for prop, value in values.items() if prop not in settings["same"].get(name, ()))
        blocks.setdefault(name, {}).setdefault(key, (state, tuple(sorted(values))))
    defaults = reports.default_states()
    leaders = {}

    def outline(name):
        states = [state for state, _ in blocks[name].values()]
        first = defaults[name].replace("waterlogged=true", "waterlogged=false")
        looks = [measure(first, 0)]
        top = [f"{int(looks[0][2][at:at + 4], 16):016b}" for at in range(0, 64, 4)] if looks[0] else []
        if top != top[::-1] or any(row != row[::-1] for row in top):
            looks += [measure(first, yard) for yard in range(1, len(yards))]
        key = name.rsplit("_", 1)[-1], len(states), next(iter(blocks[name].values()))[1], str(looks)
        if leaders.setdefault(key, name) != name:
            return {"default": looks, "as": leaders[key]}
        return {"default": looks, "states": {state.partition("[")[2].rstrip("]"): measure(state, 0) for state in states} if len(states) > 1 else {}}

    for name in blocks:
        context.case(name, lambda: outline(name))
