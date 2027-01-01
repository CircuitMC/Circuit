# SPDX-License-Identifier: AGPL-3.0-only
"""Each creature is summoned with one attribute base. Repeated trials carry their own row.

"bases" reads what every species has and refuses. Distances are measured along z from the
creature. For follow_range and tempt_range compare the farthest distance at which it came
closer. Reinforcements are random, so compare counts at 0 and 1. Falls and steps are
deterministic, and every row of a fall is one turn.
"""
from probekit.survival import Trial, move

KEYS = ("attack_knockback", "fall_damage_multiplier", "flying_speed", "follow_range", "gravity", "jump_strength",
        "safe_fall_distance", "scale", "spawn_reinforcements", "step_height", "tempt_range")
KINDS = ("zombie", "husk", "drowned", "zombified_piglin", "skeleton", "spider", "creeper", "enderman", "cow", "pig", "sheep",
         "chicken", "horse", "bee", "allay", "parrot", "wolf", "cat", "fox", "villager", "iron_golem", "ravager", "hoglin",
         "warden", "goat", "phantom", "ghast", "slime", "strider", "armor_stand", "panda", "frog", "axolotl", "rabbit")


def run(context):
    server = context.server
    trial = Trial(context, "alice", rate=100)
    alice = trial.players["alice"]
    server.setup("gamerule naturalRegeneration false", "time set midnight", "gamerule doMobLoot false")

    def body(kind, x, y, z, more="", **bases):
        listed = ",".join(f'{{id:"minecraft:{key}",base:{amount}d}}' for key, amount in bases.items())
        server.setup(f"summon {kind} {x} {y} {z} {{PersistenceRequired:1b,Tags:[\"m\"],attributes:[{listed}]{more}}}")

    def clean(z=.5):
        server.setup("?kill @e[type=!player]", "?fill -3 -60 -3 15 -48 31 air", "?clear alice", "?effect clear alice",
                     "effect give alice instant_health 1 9", f"tp alice 0.5 -60 {z} 0 0")
        server.step(25)
        trial.events()

    def bases(kind):
        clean()
        body(kind, 8.5, -60, 8.5, ",NoAI:1b")
        server.step(1)
        return {key: server.ask(f"attribute @e[tag=m,limit=1] {key} base get") for key in KEYS}

    for kind in KINDS:
        context.case(f"bases {kind}", lambda: bases(kind))

    def approach(kind, distance, held=None, **given):
        clean()
        if held:
            server.setup(f"item replace entity alice weapon.mainhand with {held}")
        body(kind, .5, -60, .5 + distance, **given)
        rows = []
        for _ in range(6):
            server.step(20)
            found = trial.entities(kind, ("Pos",))
            rows.append(round(found[0]["Pos"][2], 2) if found else None)
        return [distance, rows]

    for given in (None, 4, 12, 25):
        known = {} if given is None else {"follow_range": given}
        context.case(f"zombie follow_range {given}", lambda: [approach("zombie", d, **known) for d in (3, 5, 10, 14, 22, 28)])
    for given in (None, 3, 16):
        known = {} if given is None else {"tempt_range": given}
        context.case(f"cow tempt_range {given}", lambda: [approach("cow", d, "wheat", **known) for d in (2.5, 4, 8, 11, 15, 18)])

    def struck(kind, **given):
        clean()
        alice.batch(move(.5, -60, .5, True))
        body(kind, .5, -60, 1.7, **given)
        for _ in range(60):
            server.step(1)
            found = [e for e in trial.events("alice")["alice"] if e[0] in ("entity_velocity", "damage_event")]
            if any(e[0] == "damage_event" for e in found):
                return [e[1] for e in found if e[0] == "entity_velocity"]
        return None

    for kind in ("zombie", "hoglin"):
        for given in (None, 0, .5, 1, 3):
            known = {} if given is None else {"attack_knockback": given}
            context.case(f"{kind} attack_knockback {given}", lambda: [struck(kind, **known) for _ in range(3)])

    def called(chance):
        clean()
        server.setup("?difficulty hard", "gamerule doMobSpawning true")
        body("zombie", .5, -60, 3.5, spawn_reinforcements=chance)
        server.step(10)
        counts = []
        for _ in range(8):
            server.setup("damage @e[tag=m,limit=1] 0.5 player_attack by alice")
            server.step(12)
            counts.append(len(trial.entities("zombie", ("Pos",))))
        server.setup("?difficulty normal", "gamerule doMobSpawning false")
        return counts

    for chance in (0, .5, 1):
        context.case(f"reinforcements {chance}", lambda: [called(chance) for _ in range(4)])

    def drop(kind, **given):
        clean(28.5)
        body(kind, 5.5, -50, 5.5, **given)
        rows = []
        for _ in range(45):
            server.step(1)
            found = trial.entities(kind, ("Pos", "Motion", "Health"))
            rows.append([found[0]["Pos"][1], found[0]["Motion"][1], found[0]["Health"]] if found else None)
            if len(rows) > 2 and rows[-1] == rows[-2]:
                break
        return rows

    for key, amounts in {"gravity": (None, .02, .2, 0, -.01), "fall_damage_multiplier": (0, .5, 2),
                         "safe_fall_distance": (0, 8, 20), "scale": (.5, 2)}.items():
        for amount in amounts:
            known = {} if amount is None else {key: amount}
            context.case(f"fall of a cow {key} {amount}", lambda: drop("cow", **known))

    def sized(kind, scale):
        clean(28.5)
        body(kind, 5.5, -60, 5.5, ",NoAI:1b", scale=scale)
        server.step(1)
        reach = []
        for height in (.3, .9, 1.3, 1.5, 1.9, 2.1, 2.9, 3.8, 4.0):
            inside = server.ask(f"execute positioned 5.5 {-60 + height} 5.5 if entity @e[tag=m,dx=0,dy=0,dz=0]")
            reach.append([height, inside])
        return reach

    for kind in ("cow", "zombie"):
        for scale in (.5, 1, 2):
            context.case(f"size of a {kind} at {scale}", lambda: sized(kind, scale))

    def climb(height, amount):
        clean(10.5)
        block = {1: "stone", .5: "stone_slab"}.get(height, "stone")
        server.setup(f"fill -2 -60 5 2 -60 6 {block}")
        if height == 1.5:
            server.setup("fill -2 -59 5 2 -59 6 stone_slab")
        body("zombie", .5, -60, 2.5, step_height=amount, jump_strength=0)
        rows = []
        for _ in range(8):
            server.step(10)
            found = trial.entities("zombie", ("Pos",))
            rows.append([round(n, 3) for n in found[0]["Pos"]] if found else None)
        return rows

    for height in (.5, 1, 1.5):
        for amount in (0, .6, 1, 2):
            context.case(f"step {height} at step_height {amount}", lambda: climb(height, amount))
