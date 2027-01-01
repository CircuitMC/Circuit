# SPDX-License-Identifier: AGPL-3.0-only
"""What farm animals do on their own, seed 2718, twelve of a kind on open grass, 20 blocks apart.
Nobody is near. Per animal a path of [turn, x, z, y, body yaw, age, health], one entry where it changed by more than .002.
Compare how long an animal rests, how far and how fast it walks and how often it turns on the spot.
"with a parent" has a young one 7 blocks from an adult: see at which distance it starts and stops following.
"struck" animals lose one point at turn 10; "burning" ones stand 4 blocks from a ditch of water.
"afloat" ones start in water three blocks deep. "near a player" has one 5 blocks from a player with empty hands.
"""
from probekit import field

KINDS = ("cow", "pig", "sheep", "chicken", "mooshroom")
STEP = 20
SPOTS = [(x, z) for z in range(-48, 32, STEP) for x in range(-40, 20, STEP)]


def prepare(context):
    field.prepare(context, ("Pos", "Rotation", "Health", "Age"))


def paths(result):
    tracks = {}
    for row in result["rows"]:
        name = next(tag for tag in row["Tags"] if tag[0] in "ap" and tag[1:].isdigit())
        x, y, z = (round(v, 3) for v in row["Pos"])
        frame = [x, z, y, round(row["Rotation"][0], 1), row.get("Age", 0), round(row["Health"], 2)]
        known = tracks.setdefault(name, [])
        old = known[-1][1:] if known else None
        if old is None or any(abs(a - b) > .002 for a, b in zip(frame[:4], old[:4])) or frame[5] != old[5]:
            known.append([row["t"], *frame])
    return tracks


def run(context):
    s = context.server
    s.setup("tick rate 500", "time set noon")

    def trial(kind, ticks, age=0, parent=None, build=(), y=-60, actions=None, extra=""):
        s.setup("?kill @e[type=!player]")
        for x in range(-64, 64, 32):
            for z in range(-64, 64, 32):
                s.setup(f"?fill {x} -60 {z} {x + 31} -52 {z + 31} air", f"?fill {x} -64 {z} {x + 31} -61 {z + 31} grass_block")
        for i, (x, z) in enumerate(SPOTS):
            s.setup(*(line.format(x1=x - 4, z1=z - 4, x2=x + 4, z2=z + 4) for line in build),
                    f'summon {kind} {x}.5 {y} {z}.5 {{Age:{age},PersistenceRequired:1b,Tags:["subject","a{i}"]{extra}}}')
            if parent is not None:
                s.setup(f'summon {kind} {x + parent}.5 {y} {z}.5 {{PersistenceRequired:1b,Tags:["subject","p{i}"]}}')
        return paths(field.measure(context, ticks, actions=actions))

    pool = ("fill {x1} -63 {z1} {x2} -61 {z2} water",)
    ditch = ("fill {x2} -61 {z1} {x2} -61 {z2} water",)
    strike = {10: ("?execute as @e[tag=subject] run damage @s 1 generic",)}
    for kind in KINDS:
        context.case(f"{kind} alone", lambda: trial(kind, 2000))
        context.case(f"young {kind} alone", lambda: trial(kind, 1200, -24000))
        context.case(f"young {kind} with a parent", lambda: trial(kind, 1200, -24000, 7))
        context.case(f"{kind} struck", lambda: trial(kind, 300, actions=strike))
        context.case(f"young {kind} struck", lambda: trial(kind, 300, -24000, actions=strike))
        context.case(f"{kind} afloat", lambda: trial(kind, 400, y=-61, build=pool))
        context.case(f"young {kind} afloat", lambda: trial(kind, 400, -24000, y=-61, build=pool))
    for kind in ("cow", "pig"):
        context.case(f"{kind} burning", lambda: trial(kind, 200, build=ditch, extra=",Fire:120s"))
    alice = s.join("alice")
    for kind in KINDS:
        def watched():
            x, z = SPOTS[5]
            s.setup("gamemode survival alice", "?effect give alice resistance infinite 4 true", f"tp alice {x}.5 -60 {z + 5}.5")
            alice.look(180, 0)
            return trial(kind, 800)
        context.case(f"{kind} near a player", watched)
