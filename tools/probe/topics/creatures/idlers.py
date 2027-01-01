# SPDX-License-Identifier: AGPL-3.0-only
"""What every kind that is no monster does when nobody wants anything of it, seed 2718, twelve of a kind on open grass.
Three places for the player: none on the server, one with empty hands among the animals, and one 56 blocks away.
Swimmers start in water three blocks deep. Per animal a path of [turn, x, y, z, yaw], one entry where it changed by more
than .002 (.1 degrees), every 10 turns for swimmers and fliers, and what a client sees of its head: [turn, yaw].
Compare when a walk begins, how far it goes, its pace and rests, and how often the head turns while the body stands.
"""
from probekit import field

LAND = ("cow", "sheep", "pig", "chicken", "mooshroom", "rabbit", "goat", "llama", "trader_llama", "camel", "horse", "donkey", "mule",
        "skeleton_horse", "zombie_horse", "cat", "ocelot", "wolf", "fox", "panda", "polar_bear", "turtle", "armadillo", "sniffer",
        "villager", "wandering_trader", "snow_golem", "iron_golem", "frog", "strider")
AIR = ("bee", "parrot", "bat", "allay", "happy_ghast")
WATER = ("cod", "salmon", "tropical_fish", "pufferfish", "squid", "glow_squid", "dolphin", "tadpole", "axolotl")
SPOTS = [(x, z) for z in (-21, -7, 7, 21) for x in (-16, 0, 16)]


def prepare(context):
    field.prepare(context, ("Pos", "Rotation"), events=True)


def paths(rows, stride):
    tracks = {}
    for row in rows:
        name = next(tag for tag in row["Tags"] if tag[0] == "a" and tag[1:].isdigit())
        known = tracks.setdefault(name, [])
        if row["t"] % stride:
            continue
        frame = [*(round(v, 3) for v in row["Pos"]), round(row["Rotation"][0], 1)]
        old = known[-1][1:] if known else None
        if old is None or any(abs(a - b) > .002 for a, b in zip(frame[:3], old)) or abs(frame[3] - old[3]) > .1:
            known.append([row["t"], *frame])
    return tracks


def heads(rows):
    """Who is who follows from where it appears."""
    t, names, seen = 0, {}, {}
    for way, packet, p in rows:
        if way != "rx":
            continue
        if packet == "system_chat" and field.MARK in str(field.simple(p.get("content"))):
            t += 1
        elif packet == "spawn_entity":
            spot = min(range(len(SPOTS)), key=lambda i: abs(p["x"] - SPOTS[i][0] - .5) + abs(p["z"] - SPOTS[i][1] - .5))
            names[p["entityId"]] = f"a{spot}"
        elif packet == "entity_head_rotation" and p["entityId"] in names:
            yaw = round(p["headYaw"] * 360 / 256, 1)
            track = seen.setdefault(names[p["entityId"]], [])
            if not track or track[-1][1] != yaw:
                track.append([t, yaw])
    return seen


def run(context):
    s = context.server
    s.setup("tick rate 500", "time set noon", "difficulty normal")
    kinds = set(context.reports.names("entity_type").values())

    def trial(kind, ticks, at=None, y=-60, extra=""):
        s.setup("?kill @e[type=!player]")
        s.step(25)
        s.setup("?kill @e[type=!player]")
        # One visit for each case: a fast clock cuts a client off after some minutes.
        client = s.join("bob") if at is not None else None
        try:
            return watch(kind, ticks, client, at, y, extra)
        finally:
            if client:
                client.quit()

    def watch(kind, ticks, client, at, y, extra):
        if client:
            s.setup("gamemode survival bob", "?effect give bob resistance infinite 4 true", "?effect give bob saturation infinite 0 true",
                    f"tp bob {at}.5 -60 0.5")
            s.step(2)
            client.rows()
        for i, (x, z) in enumerate(SPOTS):
            s.setup(f'summon {kind} {x}.5 {y} {z}.5 {{Tags:["subject","a{i}"]{extra}}}')
        stride = 10 if kind in AIR + WATER else 1
        value = {"paths": paths(field.measure(context, ticks)["rows"], stride)}
        if client:
            value["heads"] = heads(client.rows())
        return value

    land = [kind for kind in LAND + AIR if kind in kinds]
    for kind in land:
        context.case(f"{kind}, nobody", lambda: trial(kind, 1200))
    for where, x, ticks in (("near", 0, 2400), ("far", 56, 1600)):
        for kind in land:
            context.case(f"{kind}, {where}", lambda: trial(kind, ticks, x))
        for kind in ("cow", "wolf"):
            context.case(f"persistent {kind}, {where}", lambda: trial(kind, ticks, x, extra=",PersistenceRequired:1b"))
    for x in range(-32, 32, 16):
        for z in range(-32, 32, 16):
            s.setup(f"fill {x} -63 {z} {x + 15} -61 {z + 15} water")
    s.setup("setblock 0 -61 0 stone")
    for where, x, ticks in (("near", 0, 2400), ("far", 56, 1600)):
        for kind in WATER:
            context.case(f"{kind}, {where}", lambda: trial(kind, ticks, x, y=-62))
