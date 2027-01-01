# SPDX-License-Identifier: AGPL-3.0-only
"""Where anything sits on anything, and what happens to those who sit there.

`seats` puts a cow on one of every kind and one of every kind on a cow, at two headings. The offset between the two
positions is the seat of the carrier plus that of the rider, so the cow's own pair separates them. All stand still
(NoAI). The other cases follow towers tick by tick: `tree` lists id, position, motion and riders, from the
saved data. Seed 1729, one copy each.
"""
from probekit.film import Film
from probekit.scene import data, entities, load, packets, passed, portal, restart

# What a command cannot place, or ends the scene by itself.
SKIP = {"player", "fishing_bobber", "ender_dragon", "wither", "lightning_bolt", "evoker_fangs", "eye_of_ender",
        "experience_orb", "ominous_item_spawner", "area_effect_cloud", "painting", "leash_knot", "item_frame", "glow_item_frame"}
YOUNG = {"Age:-24000": ("cow", "pig", "chicken", "sheep", "horse", "donkey", "mule", "llama", "camel", "goat", "wolf", "cat", "fox", "panda",
                        "polar_bear", "bee", "rabbit", "ocelot", "axolotl", "hoglin", "strider", "sniffer", "armadillo", "turtle", "mooshroom",
                        "skeleton_horse", "zombie_horse", "villager", "happy_ghast", "dolphin", "squid", "glow_squid", "trader_llama", "frog"),
         "IsBaby:1b": ("zombie", "husk", "drowned", "zombie_villager", "zombified_piglin", "piglin", "zoglin")}
KEYS = ("id", "Pos", "Motion", "OnGround", "fall_distance", "FallDistance", "Health", "HurtTime", "DeathTime", "PortalCooldown", "Tags")
STILL = "NoAI:1b"


def tree(entity):
    return {**{key: entity[key] for key in KEYS if key in entity},
            **({"Passengers": [tree(one) for one in entity["Passengers"]]} if entity.get("Passengers") else {})}


def prepare(context):
    context.film = Film(context.server)


def run(context):
    s = context.server
    s.patient = True   # what stands still may be read later; the film holds what moves
    kinds = sorted(set(context.reports.names("entity_type").values()) - SKIP)
    s.setup("tick rate 200")

    def clear():
        for _ in range(3):
            s.setup("?kill @e[type=!player]")
            s.step(21)
        s.setup("?fill -8 -60 -8 24 -40 24 air", "?fill -8 -61 -8 24 -61 24 stone")

    def every(extra=""):
        found = {}
        for row in entities(s.ask(f"execute as @e[type=!player{extra}] run data get entity @s")):
            found.setdefault((row.get("Tags") or ["?"])[0], tree(row))
        return found

    def seats(pairs, angle):
        """Each pair stands on its own spot, 4 blocks from the next."""
        clear()
        result = {}
        for start in range(0, len(pairs), 40):   # Circuit takes 128 commands in a tick
            part = pairs[start:start + 40]
            for i, (name, below, above) in enumerate(part):
                x, z = -28 + 12 * (i % 10), 30 + 12 * (i // 10)
                for role, kind, lift in (("low", below, 0), ("top", above, 4)):
                    kind, _, more = kind.partition("{")
                    s.setup(f"?summon {kind} {x}.5 {lift - 60} {z}.5 {{Rotation:[{angle}f,0f],{STILL},Tags:[{role}{i}]{',' + more if more else ''}}}")
            s.step(1)
            s.setup(*(f"?ride @e[tag=top{i},limit=1] mount @e[tag=low{i},limit=1]" for i in range(len(part))))
            s.step(2)
            for i, (name, *_) in enumerate(part):
                lines = s.ask(f"data get entity @e[tag=low{i},limit=1]")
                row = data(lines, optional=True)
                if row is None:
                    result[name] = None
                    continue
                riders = row.get("Passengers", [])
                result[name] = [row["Pos"], *[[one["Pos"], one.get("Motion"), one.get("Rotation")] for one in riders]]
            s.setup("?kill @e[type=!player]")
            s.step(21)
        return result

    for angle in (0, 90):
        context.case(f"a cow on every kind, heading {angle}", lambda: seats([(k, k, "cow") for k in kinds], angle))
        context.case(f"every kind on a cow, heading {angle}", lambda: seats([(k, "cow", k) for k in kinds], angle))
    young = [(f"{k} young", f"{k}{{{tag}", ) for tag, group in YOUNG.items() for k in group if k in kinds]
    context.case("a cow on the young", lambda: seats([(name, one, "cow") for name, one in young], 0))
    context.case("the young on a cow", lambda: seats([(name, "cow", one) for name, one in young], 0))
    sized = [(f"{k} {n}", f"{k}{{Size:{n},size:{n}") for k in ("slime", "magma_cube", "phantom") for n in (0, 1, 3, 7)]
    sized += [("sitting camel", "camel{LastPoseTick:-100L"), ("small stand", "armor_stand{Small:1b"), ("marker stand", "armor_stand{Marker:1b"),
              ("sitting cat", "cat{Sitting:1b,Tame:1b"), ("big display", "item_display{width:2f,height:2f"), ("wide interaction", "interaction{width:2f,height:3f")]
    context.case("a cow on sizes", lambda: seats([(name, one, "cow") for name, one in sized], 0))
    context.case("sizes on a cow", lambda: seats([(name, "cow", one) for name, one in sized], 0))

    def nest(*parts):
        """`parts` from the bottom: kind or kind{data. Returns the summon arguments."""
        text = ""
        for level, part in reversed(list(enumerate(parts))):
            kind, _, more = part.partition("{")
            inner = f"Tags:[level{level}]" + ("," + more if more else "") + (f",Passengers:[{text}]" if text else "")
            text = f'{{{inner}}}' if not level else f'{{id:"minecraft:{kind}",{inner}}}'
        return parts[0].partition("{")[0], text

    def free(rows):
        """A rider is part of its carrier's record. These have no carrier."""
        below = {tuple(one["UUID"]) for row in rows for one in row.get("Passengers", [])}
        return [tree(row) for row in rows if tuple(row["UUID"]) not in below]

    def watch():
        return free(entities(s.ask("execute as @e[type=!player] run data get entity @s")))

    def tower(ticks, *parts, at="8.5 -60 8.5", before=(), then=()):
        clear()
        s.setup(*before)
        kind, nbt = nest(*parts)
        result = [context.film.record(3, free, [f"summon {kind} {at} {nbt}"])]
        for command in then:
            result.append(context.film.record(ticks, free, [command]))
        return result

    still = "NoAI:1b"
    context.case("a fall of eight blocks", lambda: tower(40, f"pig{{{still}", f"chicken{{{still}", f"zombie{{{still}", at="8.5 -52 8.5", then=["time set noon"]))
    context.case("a push", lambda: tower(20, "armor_stand", f"cow{{{still}", then=["data merge entity @e[tag=level0,limit=1] {Motion:[0.6d,0.4d,0.2d]}"]))
    context.case("the carrier dies", lambda: tower(24, f"pig{{{still}", f"cow{{{still}", f"sheep{{{still}", then=["kill @e[tag=level0]"]))
    context.case("the middle dies", lambda: tower(24, f"pig{{{still}", f"cow{{{still}", f"sheep{{{still}", then=["kill @e[tag=level1]"]))
    context.case("the rider dies", lambda: tower(24, f"pig{{{still}", f"cow{{{still}", then=["kill @e[tag=level1]"]))
    context.case("the carrier is struck", lambda: tower(14, f"pig{{{still}", f"cow{{{still}", then=["damage @e[tag=level0,limit=1] 2 minecraft:generic"]))
    context.case("dismount beside a wall", lambda: tower(
        6, f"pig{{{still}", f"cow{{{still}", f"chicken{{{still}", before=("fill 9 -60 7 9 -58 9 stone",),
        then=["ride @e[tag=level2,limit=1] dismount", "ride @e[tag=level1,limit=1] dismount"]))
    context.case("the rider is moved away", lambda: tower(4, f"pig{{{still}", f"cow{{{still}", then=["tp @e[tag=level1] 12.5 -60 12.5"]))
    context.case("the carrier is moved", lambda: tower(4, f"pig{{{still}", f"cow{{{still}", f"chicken{{{still}", then=["tp @e[tag=level0] 30.5 -60 12.5 90 0"]))

    def several():
        clear()
        s.setup(f"summon cow 8.5 -60 8.5 {{{still},Tags:[base]}}", *(f"summon {k} {3 + 2 * i}.5 -60 3.5 {{{still},Tags:[one,r{i}]}}"
                                                                     for i, k in enumerate(("pig", "chicken", "sheep"))))
        s.step(1)
        rows = []
        for i in range(3):
            rows.append(context.film.record(2, free, [f"ride @e[tag=r{i},limit=1] mount @e[tag=base,limit=1]"]))
        rows.append(context.film.record(2, free, ["ride @e[tag=r0,limit=1] dismount"]))
        for hull in ("minecart", "oak_boat", "oak_chest_boat", "hopper_minecart", "horse{Tame:1b," + still):
            clear()
            kind, _, more = hull.partition("{")
            s.setup(f"summon {kind} 8.5 -60 8.5 {{Tags:[base]{',' + more if more else ''}}}",
                    *(f"summon {k} {3 + 2 * i}.5 -60 3.5 {{{still},Tags:[one,r{i}]}}" for i, k in enumerate(("pig", "chicken", "sheep"))))
            s.step(2)
            rows.append([hull, *(context.film.record(2, free, [f"?ride @e[tag=r{i},limit=1] mount @e[tag=base,limit=1]"]) for i in range(3))])
        return rows
    context.case("several on one carrier", several)

    def players():
        clear()
        alice = s.join("alice")
        s.step(2)
        rows = []
        for hull in ("cow", "zombie", "armor_stand", "item_display", "boat", "spider", "hopper_minecart", "pig", "villager", "arrow"):
            clear()
            kind = "oak_boat" if hull == "boat" else hull
            s.setup("tp alice 3.5 -60 3.5", f"summon {kind} 8.5 -60 8.5 {{{still},Tags:[base]}}", f"summon chicken 5.5 -60 3.5 {{{still},Tags:[bird]}}")
            s.step(2)
            reply = s.ask("ride alice mount @e[tag=base,limit=1]")
            s.step(2)
            more = s.ask("ride @e[tag=bird,limit=1] mount @e[tag=base,limit=1]")
            s.step(2)
            seat = [s.ask("data get entity alice Pos"), watch()]
            s.setup("tp @e[tag=base] 12.5 -58 12.5")
            s.step(1)
            moved = s.ask("data get entity alice Pos")
            s.setup("?kill @e[tag=base]")
            s.step(1)
            dead = s.ask("data get entity alice Pos")
            s.step(21)
            rows.append([hull, reply, more, seat, moved, dead, s.ask("data get entity alice Pos"),
                         s.ask("ride alice dismount"), packets(context, alice.rows(), ("set_passengers", "position"))])
        alice.quit()
        return rows
    context.case("players on any kind", players)

    def crossing():
        """What a player earns who is taken to another level by what they ride."""
        clear()
        load(s, "the_nether", -16, -16, 15, 15)
        s.setup("execute in minecraft:the_nether run fill -2 63 -2 12 63 12 stone", "execute in minecraft:the_nether run fill -2 64 -2 12 67 12 air")
        alice = s.join("alice")
        s.step(2)
        rows = []
        for hull in ("pig", "cow", "oak_boat"):
            clear()
            s.setup("execute in minecraft:overworld run tp alice 3.5 -60 3.5", f"summon {hull} 8.5 -60 8.5 {{{still},Tags:[base]}}")
            s.step(2)
            s.setup("?advancement revoke alice everything", "ride alice mount @e[tag=base,limit=1]")
            s.step(2)
            s.setup("execute in minecraft:the_nether run tp @e[tag=base] 5 64 5")
            s.step(3)
            rows.append([hull, s.ask("data get entity alice Dimension"), s.ask("data get entity alice Pos"), *(
                passed(s.ask(f"execute if entity @a[name=alice,advancements={{minecraft:{name}=true}}]"))
                for name in ("story/enter_the_nether", "nether/root")), s.ask("ride alice dismount")])
        alice.quit()
        return rows
    context.case("a ridden body is moved to another level", crossing)

    def away():
        clear()
        seat = f"summon cow 15.95 -60 8.5 {{{still},Rotation:[0f,0f],Tags:[base]}}"
        s.setup(seat, f"summon pig 3.5 -60 3.5 {{{still},Tags:[r0]}}", f"summon oak_boat 6.5 -60 12.5 {{Rotation:[0f,0f],Tags:[raft]}}",
                "summon minecart 2.5 -60 12.5 {Tags:[cart],Passengers:[{id:\"minecraft:pig\",Tags:[rail],NoAI:1b,Passengers:[{id:\"minecraft:chicken\",NoAI:1b}]}]}")
        s.step(1)
        s.setup("ride @e[tag=r0,limit=1] mount @e[tag=base,limit=1]")
        s.step(3)
        result = {"before": watch()}
        s.setup("forceload remove all")
        s.step(400)
        result["unloaded"] = not passed(s.ask("execute if loaded 8 -60 8"))
        s.load(-32, -32, 111, 111)
        s.step(10)
        result["back"] = watch()
        restart(s)
        s.step(3)
        result["restart"] = watch()
        load(s, "the_nether", -16, -16, 15, 15)
        s.setup("execute in minecraft:the_nether run fill -5 63 -4 10 73 6 air", *portal(0, 64, 0, "the_nether"), *portal(19, -59, 14))
        clear()
        kind, nbt = nest(f"pig{{{still}", f"cow{{{still}", f"chicken{{{still}")
        result["portal"] = context.film.record(6, free, [f"summon {kind} 20.5 -58.9 14.5 {nbt}"])
        return result
    context.case("unloading, a restart and a portal", away)
