# SPDX-License-Identifier: AGPL-3.0-only
"""Where animals in small pens look while a player with empty hands stands still, seed 2718.
Twelve of a kind, each in a pen of one block with a fence around it, 3 to 10 blocks from the player in the four directions.
What a client sees of a head: [turn, yaw], and of the body and pitch: [turn, yaw, pitch]. An animal that turns toward
the player keeps its eyes on it. Compare up to which distance that happens, how often, and for how long.
"""
from probekit import field

KINDS = ("cow", "sheep", "pig", "chicken", "mooshroom", "rabbit", "goat", "llama", "horse", "donkey", "cat", "ocelot", "wolf", "fox", "panda",
         "polar_bear", "turtle", "armadillo", "villager", "wandering_trader", "snow_golem", "iron_golem", "parrot", "strider")
SPOTS = [(d * dx, d * dz) for (dx, dz), ds in zip(((1, 0), (0, 1), (-1, 0), (0, -1)), ((3, 6, 9), (4, 7, 10), (3, 5, 8), (4, 6, 9))) for d in ds]


def prepare(context):
    field.prepare(context, ("Pos", "Rotation"), events=True)


def angles(rows):
    t, names, heads, bodies = 0, {}, {}, {}
    for way, packet, p in rows:
        if way != "rx":
            continue
        if packet == "system_chat" and field.MARK in str(field.simple(p.get("content"))):
            t += 1
        elif packet == "spawn_entity":
            spot = min(range(len(SPOTS)), key=lambda i: abs(p["x"] - SPOTS[i][0] - .5) + abs(p["z"] - SPOTS[i][1] - .5))
            names[p["entityId"]] = f"a{spot}"
        elif packet == "entity_head_rotation" and p["entityId"] in names:
            heads.setdefault(names[p["entityId"]], []).append([t, round(p["headYaw"] * 360 / 256, 1)])
        elif packet in ("entity_look", "entity_move_look") and p["entityId"] in names:
            bodies.setdefault(names[p["entityId"]], []).append([t, round(p["yaw"] * 360 / 256, 1), round(p["pitch"] * 360 / 256, 1)])
    return {"heads": heads, "bodies": bodies}


def run(context):
    s = context.server
    s.setup("tick rate 500", "time set noon", "difficulty normal")
    for x, z in SPOTS:
        s.setup(f"fill {x - 1} -60 {z - 1} {x + 1} -60 {z + 1} oak_fence")
    for x, z in SPOTS:
        s.setup(f"setblock {x} -60 {z} air")

    def trial(kind):
        s.setup("?kill @e[type=!player]")
        s.step(25)
        s.setup("?kill @e[type=!player]")
        bob = s.join("bob")
        try:
            s.setup("gamemode survival bob", "?effect give bob resistance infinite 4 true", "?effect give bob saturation infinite 0 true",
                    "?setblock 0 -61 0 stone", "tp bob 0.5 -60 0.5")
            s.step(2)
            bob.rows()
            for i, (x, z) in enumerate(SPOTS):
                s.setup(f'summon {kind} {x}.5 -60 {z}.5 {{Tags:["subject","a{i}"]}}')
            field.measure(context, 2000)
            return angles(bob.rows())
        finally:
            bob.quit()

    for kind in KINDS:
        context.case(kind, lambda: trial(kind))
