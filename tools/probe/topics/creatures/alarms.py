# SPDX-License-Identifier: AGPL-3.0-only
"""What a blow interrupts, seed 2718. Twelve of a kind lose one point of magic damage at turn 60.
"food": a player eight blocks away holds what they eat from the start, and they walk up to it. "love": all are in love.
"adult": the young, one point each, with one unhurt adult that walks. Per animal a path of [turn, x, y, z, yaw] as in
creatures/flights. Compare whether they run off at once, and in which turn they come back to what they did before.
"""
from probekit import field

FOOD = {"cow": "wheat", "sheep": "wheat", "pig": "carrot", "chicken": "wheat_seeds"}
SPOTS = [(x, z) for z in (-6, -2, 2, 6) for x in (-6, -3, 0)]


def prepare(context):
    field.prepare(context, ("Pos", "Rotation", "Health"))


def paths(rows):
    tracks = {}
    for row in rows:
        name = next((tag for tag in row["Tags"] if tag[0] == "a" and tag[1:].isdigit()), None)
        if name is None:
            continue
        known = tracks.setdefault(name, [])
        frame = [*(round(v, 3) for v in row["Pos"]), round(row["Rotation"][0], 1)]
        old = known[-1][1:] if known else None
        if old is None or any(abs(a - b) > .002 for a, b in zip(frame[:3], old)) or abs(frame[3] - old[3]) > .1:
            known.append([row["t"], *frame])
    return tracks


def run(context):
    s = context.server
    s.setup("tick rate 500", "time set noon", "difficulty normal")
    bob = s.join("bob")

    def trial(kind, what):
        s.setup("?kill @e[type=!player]")
        s.step(25)
        s.setup("?kill @e[type=!player]", "gamemode survival bob", "?effect give bob resistance infinite 4 true", "tp bob 8.5 -60 0.5",
                f"item replace entity bob weapon.mainhand with {FOOD[kind] if what == 'food' else 'air'}")
        s.step(5)
        extra = "InLove:600," if what == "love" else "Age:-24000," if what == "adult" else ""
        for i, (x, z) in enumerate(SPOTS):
            s.setup(f'summon {kind} {x}.5 -60 {z}.5 {{{extra}Tags:["subject","a{i}"]}}')
        if what == "adult":
            s.setup(f'summon {kind} 4.5 -60 0.5 {{Tags:["subject","a12"]}}')
        blow = "execute as @e[tag=subject,tag=!a12] run damage @s 1 magic"
        return paths(field.measure(context, 300, actions={60: (blow,)})["rows"])

    for kind in FOOD:
        for what in ("food", "love", "adult"):
            context.case(f"{kind}, {what}", lambda: trial(kind, what))
