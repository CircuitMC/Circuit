# SPDX-License-Identifier: AGPL-3.0-only
"""Which creatures keep a player out of bed. Each stands three blocks from the pillow without a
mind of its own. `said` is the answer of the bed, `asleep` the state one turn later. The edges
move one zombie along each axis to find the box, once with a small body to separate its center
from its outline. Anger is given in the saved form. The place trials move the player or close
the space above the bed and repeat the click with the same bed. Seed 1729, night, one trial each.
"""
from probekit.scene import body, packets, passed

SEEN = ("system_chat", "action_bar")
SPARED = {"ender_dragon", "player"}


def run(context):
    s = context.server
    s.setup("tick rate 100", "setworldspawn 0 -60 0", "fill -2 -61 -2 30 -61 30 stone", "time set midnight")
    alice = s.join("alice")
    s.step(3)

    def bed():
        s.setup("?kill @e[type=!player]", "?fill 4 -60 4 12 -56 12 air", "?setblock 8 -60 8 air",
                "gamemode survival alice", "tp alice 7.5 -60 6.5 0 30", "spawnpoint alice 0 -60 0")
        s.step(21)
        s.setup("?kill @e[type=!player]", "setblock 7 -60 8 red_bed[part=foot,facing=east]", "?setblock 8 -60 8 red_bed[part=head,facing=east]")

    def click(x=7):
        s.step()
        alice.rows()
        alice.use_on(x, -60, 8, face=2)
        alice.request(op="settle")
        said = packets(context, alice.rows(), SEEN)
        s.step()
        state = body(s, "alice", "SleepTimer respawn SpawnX Pos", optional=True)
        return {"said": said, "asleep": bool(state["SleepTimer"]), "bound": state["respawn"] or state["SpawnX"], "pos": state["Pos"]}

    def near(kind, extra="", at="11.5 -60 8.5"):
        bed()
        data = "NoAI:1b,NoGravity:1b,PersistenceRequired:1b" + ("," + extra if extra else "")
        s.setup(f"summon {kind} {at} {{{data}}}")
        result = click()
        result["there"] = passed(s.ask(f"execute if entity @e[type={kind}]"))
        return result

    kinds = sorted(name for name in context.reports.names("entity_type").values() if name not in SPARED)
    for kind in kinds:
        # Everything that has health and a mind answers to an attribute, and the rest cannot be a monster.
        bed()
        s.setup(f"?summon {kind} 11.5 -60 8.5 {{NoAI:1b,NoGravity:1b}}")
        if not any("value of attribute" in line.lower() for line in s.ask(f"attribute @e[type={kind},limit=1] max_health base get")):
            continue
        context.case(f"kind {kind}", lambda: near(kind))

    for name, kind, extra in (("young zombie", "zombie", "IsBaby:1b"), ("named zombie", "zombie", 'CustomName:"Bob"'),
                              ("silent zombie", "zombie", "Silent:1b"), ("zombie in armor", "zombie", "Invulnerable:1b"),
                              ("angry piglin", "zombified_piglin", "AngerTime:600"), ("angry enderman", "enderman", "AngerTime:600"),
                              ("angry wolf", "wolf", "AngerTime:600"), ("invisible zombie", "zombie", "active_effects:[{id:invisibility,duration:99}]")):
        context.case(name, lambda: near(kind, extra))

    def anger(kind):
        bed()
        uuid = s.ask("data get entity alice UUID")[0].partition("data: ")[2]
        s.setup(f"summon {kind} 11.5 -60 8.5 {{NoAI:1b,NoGravity:1b,AngerTime:600,AngryAt:{uuid}}}")
        return click()
    for kind in ("zombified_piglin", "enderman", "wolf"):
        context.case(f"{kind} angry at the player", lambda: anger(kind))

    def rider():
        bed()
        s.setup("summon chicken 11.5 -60 8.5 {NoAI:1b,Passengers:[{id:zombie,NoAI:1b,IsBaby:1b}]}")
        return click()
    context.case("rider", rider)

    def mode(name):
        bed()
        s.setup(f"gamemode {name} alice", "summon zombie 11.5 -60 8.5 {NoAI:1b}")
        return click()
    for name in ("creative", "adventure"):
        context.case(f"zombie and {name}", lambda: mode(name))

    def noon():
        bed()
        s.setup("time set noon", "summon zombie 11.5 -60 8.5 {NoAI:1b}")
        result = click()
        s.setup("time set midnight")
        return result
    context.case("zombie at noon", noon)

    for axis, direction in (("x", 1), ("x", -1), ("y", 1), ("y", -1), ("z", 1), ("z", -1)):
        rows = ((7.5, 7.79, 7.81, 8.0, 8.29, 8.31, 8.5, 8.79, 8.81, 9.31) if axis != "y" else
                (3.0, 4.0, 4.49, 4.51, 4.99, 5.01, 5.51, 6.01) if direction > 0 else (4.0, 5.0, 5.94, 5.96, 6.44, 6.46, 6.94, 6.96, 7.46, 8.0))
        for d in rows:
            at = [8.5, -60.0, 8.5]
            at["xyz".index(axis)] += d * direction
            place = " ".join(f"{n:.2f}" for n in at)
            context.case(f"edge {axis} {d * direction}", lambda: near("zombie", at=place))
    for d in (8.19, 8.21, 8.49, 8.51):
        context.case(f"small edge x {d}", lambda: near("silverfish", at=f"{8.5 + d:.2f} -60 8.5"))

    def stand(x, y, z):
        bed()
        s.setup(f"?fill {int(x)} -60 {int(z)} {int(x)} {y - 1} {int(z)} stone" if y > -60 else "?fill 0 -60 0 0 -60 0 air",
                f"tp alice {x} {y} {z} 0 30")
        return [click(7), click(8)]
    for x, y, z in ((3.9, -60, 8.5), (4.1, -60, 8.5), (4.4, -60, 8.5), (4.6, -60, 8.5), (11.4, -60, 8.5), (11.6, -60, 8.5), (12.4, -60, 8.5), (8.5, -60, 4.9),
                    (8.5, -60, 5.1), (8.5, -60, 5.6), (8.5, -58, 6.5), (8.5, -57, 6.5), (8.5, -60, 11.9), (8.5, -60, 12.1)):
        context.case(f"standing at {x} {y} {z}", lambda: stand(x, y, z))

    def roof(block, x):
        bed()
        s.setup(f"setblock {x} -59 8 {block}")
        return click()
    for block in ("stone", "glass", "oak_slab[type=bottom]", "oak_slab[type=top]", "oak_leaves", "water", "white_carpet", "oak_fence", "cobweb",
                  "oak_trapdoor[half=top]", "chest", "ladder[facing=north]", "white_bed[part=foot]", "scaffolding", "iron_bars", "soul_sand"):
        for x in (7, 8):
            context.case(f"{block} over {'foot' if x == 7 else 'head'}", lambda: roof(block, x))

    def second():
        bed()
        bob = s.join("bob")
        s.setup("tp bob 8.5 -60 10.5 180 30")
        s.step(2)
        bob.use_on(8, -60, 8, face=3)
        bob.request(op="settle")
        s.step()
        first = [click(7), body(s, "bob", "SleepTimer Pos")]
        bob.quit()
        s.step(2)
        return first + [[passed(row) for row in s.answers([f"execute if block {x} -60 8 red_bed[occupied=true]" for x in (7, 8)], asking=True)], click(7)]
    context.case("taken bed", second)

    def hour(time, sky):
        s.setup(f"weather {sky}")
        s.step(120)
        bed()
        s.setup(f"time set {time}")
        s.step()
        result = click()
        s.setup("weather clear", "time set midnight")
        return result
    for time in (0, 11000, 12000, 12009, 12010, 12011, 12541, 12542, 12543, 13000, 23458, 23459, 23460, 23461, 23991, 23992, 23993):
        for sky in ("clear", "rain", "thunder"):
            if sky == "thunder" and time != 11000 or sky == "rain" and time in (11000, 13000):
                continue
            context.case(f"{sky} at {time}", lambda: hour(time, sky))
    for time in (1000, 6000):
        context.case(f"thunder at {time}", lambda: hour(time, "thunder"))
