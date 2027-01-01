# SPDX-License-Identifier: AGPL-3.0-only
"""Bodies that share space push each other. Each trial is one pair, or a small group, 8 blocks from the next.
Most bodies have no mind, so nothing but the push changes Motion: compare its first turns for both bodies.
"zombie, then each" and "each, then zombie" differ in who takes the first turn. Pairs that never move do not push.
"groups" have minds but no speed, seed 2718: compare how fast they spread, not each path.
Rows per trial: name of the body, then [turn, x, y, z, vx, vy, vz] of every turn where one changed.
"""
from probekit import field

LARGE = ("ender_dragon", "ghast", "giant")
OTHERS = ("oak_boat", "minecart", "chest_minecart", "armor_stand", "item", "arrow", "marker", "interaction", "item_display", "tnt",
          "experience_orb", "end_crystal", "falling_block", "fireball", "shulker_bullet", "area_effect_cloud")
LIVING = ("allay", "armadillo", "axolotl", "bat", "bee", "blaze", "bogged", "breeze", "camel", "cat", "cave_spider", "chicken", "cod", "cow",
          "creaking", "creeper", "dolphin", "donkey", "drowned", "elder_guardian", "enderman", "endermite", "evoker", "fox", "frog",
          "glow_squid", "goat", "guardian", "hoglin", "horse", "husk", "illusioner", "iron_golem", "llama", "magma_cube", "mooshroom",
          "mule", "ocelot", "panda", "parrot", "phantom", "pig", "piglin", "piglin_brute", "pillager", "polar_bear", "pufferfish", "rabbit",
          "ravager", "salmon", "sheep", "shulker", "silverfish", "skeleton", "skeleton_horse", "slime", "sniffer", "snow_golem", "spider",
          "squid", "stray", "strider", "tadpole", "trader_llama", "tropical_fish", "turtle", "vex", "villager", "vindicator",
          "wandering_trader", "warden", "witch", "wither", "wither_skeleton", "wolf", "zoglin", "zombie", "zombie_horse", "zombie_villager",
          "zombified_piglin", "happy_ghast")
STILL = "NoAI:1b,NoGravity:1b,Silent:1b,PersistenceRequired:1b,Invulnerable:1b"


def prepare(context):
    field.prepare(context, ("Pos", "Motion"), selectors=("@e[tag=subject]", "@a"), events=True)


def paths(result):
    tracks = {}
    for row in result["rows"]:
        name = next((tag for tag in row.get("Tags", ()) if tag[-1].isdigit()), "player")
        frame = [*row["Pos"], *row["Motion"]]
        known = tracks.setdefault(name, [])
        if not known or known[-1][1:] != frame:
            known.append([row["t"], *frame])
    return tracks


def run(context):
    s = context.server
    s.setup("tick rate 500", "time set midnight")
    s.setup("gamerule maxEntityCramming 0")

    def trial(groups, ticks=8, before=(), step=8, build=None):
        """A group is a list of (kind, offset, extra data)."""
        for kind in ("slime", "magma_cube"):   # no smaller ones where the last ones die
            s.setup(f"?execute as @e[type={kind}] run data merge entity @s {{Size:0}}")
        field.clear(s)
        s.setup(*(f"?fill {x} -60 {z} {x + 47} -52 {z + 47} air" for x in (-48, 0) for z in (-48, 0)), *before)
        width = 88 // step
        bodies, built = {}, []
        for i, group in enumerate(groups):
            x, z = -44 + step * (i % width), -44 + step * (i // width)
            for line in (build or {}).get(i, ()):
                built.append(line.format(x=x, z=z, x1=x - 3, z1=z - 3, x2=x + 3, z2=z + 3))
                s.setup(built[-1])
            for j, (kind, (dx, dy, dz), extra) in enumerate(group):
                name = f'{"abcdefghijkl"[j]}{i}'
                bodies[name] = [kind, extra, x + .5 + dx, -60 + dy, z + .5 + dz]
                s.setup(f'?summon {kind} {x + .5 + dx} {-60 + dy} {z + .5 + dz} {{{extra + "," if extra else ""}Tags:["subject","{name}"]}}')
        return {"bodies": bodies, "built": built, **paths(field.measure(context, ticks))}

    at, near = (0, 0, 0), (.2, 0, .1)
    still = ("zombie", at, STILL)
    known = context.reports.names("entity_type").values()
    kinds, others = ([kind for kind in names if kind in known] for names in (LIVING, OTHERS))
    context.case("zombie, then each", lambda: {"kinds": kinds, **trial([[still, (kind, near, STILL)] for kind in kinds])})
    context.case("each, then zombie", lambda: {"kinds": kinds, **trial([[(kind, near, STILL), still] for kind in kinds])})
    context.case("two of each", lambda: {"kinds": kinds, **trial([[(kind, at, STILL), (kind, near, STILL)] for kind in kinds])})
    context.case("large ones", lambda: {"kinds": LARGE, **trial([[still, (kind, (1, 0, .5), STILL)] for kind in LARGE], step=44)})
    context.case("zombie, then others", lambda: {"kinds": others, **trial([[still, (kind, near, "NoGravity:1b")] for kind in others])})
    spans = [(0, 0), (.005, 0), (.0099, 0), (.01, 0), (.0101, 0), (.02, .01), (.1, 0), (.1, .1), (.3, 0), (.3, .2), (0, -.4), (.5, .5), (.59, 0), (.5999, 0),
             (.6, 0), (.61, 0), (.59, .59), (-.3, .1)]
    context.case("distances", lambda: {"spans": spans, **trial([[still, ("zombie", (dx, 0, dz), STILL)] for dx, dz in spans])})
    context.case("distances of ravagers", lambda: trial([[("ravager", at, STILL), ("ravager", (dx, 0, dz), STILL)]
                                                        for dx, dz in ((.1, 0), (.9, .2), (1, 1), (1.2, .3), (1.5, -1.2), (1.9, 1.9), (1.96, 0))]))
    context.case("heights", lambda: trial([[still, ("zombie", (.2, dy, .1), STILL)] for dy in (-1.96, -1.95, -1.9, -1, -.1, .1, 1, 1.9, 1.94, 1.95, 1.96)]))
    context.case("sizes", lambda: trial([[still, (kind, (.3, 0, .1), f"{STILL},{extra}")] for kind, extra in (
        ("zombie", "IsBaby:1b"), ("cow", "Age:-24000"), ("slime", "Size:0"), ("slime", "Size:3"), ("magma_cube", "Size:1"), ("pufferfish", "PuffState:2"))]))
    context.case("three at once", lambda: trial([[("zombie", p, STILL) for p in ps] for ps in (
        (at, (.2, 0, 0), (-.2, 0, 0)), (at, (.2, 0, 0), (.4, 0, 0)), (at, (.1, 0, .2), (-.3, 0, .1)), ((.4, 0, 0), at, (.1, 0, .3)))]))
    context.case("conditions", lambda: trial([
        [still, ("zombie", near, STILL + ",Health:0f")], [("zombie", at, STILL + ",Health:0f"), ("zombie", near, STILL)],
        [still, ("shulker", (.7, 0, 0), STILL)], [("shulker", (0, 0, 0), STILL), ("zombie", (.7, 0, .1), STILL)],
        [still, ("zombie", near, STILL + ",active_effects:[{id:invisibility,duration:400}]")],
        [still, ("zombie", near, STILL + ',Passengers:[{id:"minecraft:zombie",NoAI:1b}]')],
        [("minecart", at, 'NoGravity:1b,Passengers:[{id:"minecraft:zombie",NoAI:1b,Tags:["subject","r5"]}]'), ("zombie", near, STILL)],
        [("zombie", at, STILL + ",attributes:[{id:knockback_resistance,base:1d}]"), ("zombie", near, STILL + ",attributes:[{id:knockback_resistance,base:1d}]")],
        [("zombie", at, STILL + ",attributes:[{id:movement_speed,base:0d}]"), ("zombie", near, STILL)],
        [still, still, ("zombie", near, STILL)],
        [("armor_stand", at, "NoGravity:1b"), ("armor_stand", near, "NoGravity:1b")],
    ]))
    def asleep():
        bed = ("setblock {x} -60 {z} red_bed[part=head,facing=east]", "?setblock {x} -61 {z} stone")
        result = trial([[("villager", (0, .5625, 0), f"{STILL},SleepingX:{-44 + 8 * i},SleepingY:-60,SleepingZ:-44"), ("zombie", (.2, .6, .1), STILL)]
                        for i in range(2)], build={0: bed, 1: bed})
        return {**result, "asleep": s.ask("execute as @e[type=villager] run data get entity @s SleepingX")}
    context.case("beside a sleeper", asleep)
    sea = {i: ("fill {x1} -60 {z1} {x2} -56 {z2} water",) for i in range(4)}
    loose = "Silent:1b,PersistenceRequired:1b"
    context.case("in water", lambda: trial([[(kind, (0, 1, 0), loose), (kind, (.1, 1, .05), loose)] for kind in ("squid", "cod", "dolphin", "guardian")], 40, build=sea))
    ladder = {i: ("setblock {x} -60 {z} ladder[facing=north]", "setblock {x} -59 {z} ladder[facing=north]") for i in (0, 1)}
    context.case("on a ladder", lambda: trial([[still, ("zombie", (.2, 0, .1), STILL)], [still, ("zombie", (.55, 0, .1), STILL)],
                                               [("zombie", (.55, 0, .1), STILL), still]], build={**ladder, 2: ladder[0]}))
    for rule in ("always", "never", "pushOtherTeams", "pushOwnTeam"):
        before = ("?team add red", "?team add blue", f"?team modify red collisionRule {rule}", "?team modify blue collisionRule always")
        red, blue = STILL + ',Team:"red"', STILL + ',Team:"blue"'
        context.case(f"teams {rule}", lambda: trial([[("zombie", at, a), ("zombie", near, b)] for a, b in (
            (red, red), (red, blue), (blue, red), (red, STILL), (STILL, red))], before=before))
    mind = "Silent:1b,PersistenceRequired:1b,attributes:[{id:movement_speed,base:0d}]"
    for kind in ("zombie", "cow", "villager", "chicken", "spider", "slime"):
        extra = mind + (",Size:1" if kind == "slime" else "")
        context.case(f"groups of {kind}", lambda: trial([[(kind, (dx, 0, dz), extra) for dx, dz in ps] for ps in (
            ((0, 0), (.1, 0)), ((0, 0), (.1, 0)), ((0, 0), (.3, .2)), ((0, 0), (.3, .2)),
            ((0, 0), (.1, .1), (-.1, .1), (0, -.1)), ((0, 0), (.1, .1), (-.1, .1), (0, -.1)),
            tuple((.05 * i, .03 * (i % 4)) for i in range(10)), tuple((.05 * i, .03 * (i % 4)) for i in range(10)))], 60))
    alice = s.join("alice")
    for mode, sneak in (("survival", False), ("creative", False), ("survival", True), ("spectator", False)):
        def beside():
            field.clear(s)
            s.setup(f"gamemode {mode} alice", "?effect give alice resistance infinite 4 true", "tp alice 4.5 -60 4.5 0 0")
            s.step(5)
            alice.sneak(sneak)
            s.step(3)
            s.setup(f'summon zombie 4.7 -60 4.6 {{{STILL},Tags:["subject","a0"]}}', f'summon cow 4.3 -60 4.4 {{{STILL},Tags:["subject","b0"]}}')
            result = field.measure(context, 8, viewers=(alice,))
            alice.sneak(False)
            return {**paths(result), "packets": [p for p in result["alice"] if "velocity" in p[1]]}
        context.case(f"player in {mode}{' sneaking' if sneak else ''}", beside)
