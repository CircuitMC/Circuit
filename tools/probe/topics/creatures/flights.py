# SPDX-License-Identifier: AGPL-3.0-only
"""What makes an animal flee, where to, how fast and for how long, seed 2718. Twelve of a kind on open grass lose one
point at turn 10 by a command that names the damage, some of it by a player or a zombie that stands still 30 blocks away.
Per animal a path of [turn, x, y, z, yaw], one entry where it changed by more than .002 (.1 degrees).
Compare from which turn it runs, its pace, how long the legs are and when it goes back to its usual walks.
"""
from probekit import field

from probekit import Unsupported

SPOTS = [(x, z) for z in (-21, -7, 7, 21) for x in (-16, 0, 16)]
CAUSES = ("generic", "player_attack by bob", "mob_attack by zombie", "arrow", "fall", "in_fire", "on_fire", "lava", "hot_floor", "campfire",
          "cactus", "sweet_berry_bush", "lightning_bolt", "freeze", "drown", "in_wall", "starve", "magic", "indirect_magic", "wither", "sting",
          "thorns by bob", "explosion", "falling_block", "stalagmite", "cramming", "sonic_boom", "dry_out", "fireworks")
FARM = ("sheep", "pig", "chicken", "mooshroom")
OTHERS = ("rabbit", "goat", "llama", "camel", "horse", "donkey", "cat", "ocelot", "fox", "panda", "polar_bear", "turtle", "armadillo",
          "villager", "wandering_trader", "parrot", "strider", "frog", "snow_golem", "allay", "sniffer")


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

    def trial(kind, cause, age=0):
        s.setup("?kill @e[type=!player]")
        s.step(25)
        s.setup("?kill @e[type=!player]", "gamemode survival bob", "?effect give bob resistance infinite 4 true", "tp bob 30.5 -60 0.5",
                'summon zombie 30.5 -60 4.5 {NoAI:1b,Tags:["foe"],equipment:{head:{id:"stone",count:1}},ArmorItems:[{},{},{},{id:"stone",count:1}]}')
        for i, (x, z) in enumerate(SPOTS):
            s.setup(f'summon {kind} {x}.5 -60 {z}.5 {{Age:{age},Tags:["subject","a{i}"]}}')
        who = cause.replace("by bob", "by @p[name=bob]").replace("by zombie", "by @e[tag=foe,limit=1]")
        name, _, source = who.partition(" ")
        return paths(field.measure(context, 400, actions={10: (f"execute as @e[tag=subject] run damage @s 1 {name} {source}".strip(),)})["rows"])

    if s.kind == "circuit":
        raise Unsupported("logs of this length")
    for cause in CAUSES:
        context.case(f"cow, {cause}", lambda: trial("cow", cause))
    for kind in FARM:
        for cause in ("generic", "player_attack by bob", "mob_attack by zombie"):
            context.case(f"{kind}, {cause}", lambda: trial(kind, cause))
    for kind in ("cow", *FARM):
        context.case(f"young {kind}, player_attack by bob", lambda: trial(kind, "player_attack by bob", -24000))
    for kind in OTHERS:
        for cause in ("player_attack by bob", "on_fire"):
            context.case(f"{kind}, {cause}", lambda: trial(kind, cause))
