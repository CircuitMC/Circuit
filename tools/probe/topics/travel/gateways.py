# SPDX-License-Identifier: AGPL-3.0-only
"""The ground around an exit that is not exact. In an empty column of sixteen blocks' reach a single
block at a known offset tells how far the search goes: an arrival on top of it means it was found. Pairs
of blocks decide between heights and sides, and odd blocks tell what counts as ground. The
exit itself is at 300 80 0. Then bodies that wait together: the turn in which each one goes gives the
rest of the gateway, also for one that has just been placed or was saved old. Seed 1729.
"""
from probekit.scene import body, data, load, packets, passed, samples

END = "execute in minecraft:the_end run "
GATE = (110, 90, 0)


def run(context):
    s = context.server
    s.setup("tick rate 100", "setworldspawn 8 -60 8")
    load(s, "the_end", 96, -16, 127, 15)
    load(s, "the_end", 256, -48, 351, 47)
    clear = [f"?{END}fill {x} {y} {z} {x + 31} {y + 31} {z + 31} air" for x in (256, 288, 320) for z in (-48, -16, 16) for y in range(0, 192, 32)]
    s.setup(*clear, f"?{END}fill 100 80 -10 120 100 10 air", "?kill @e[type=!player]")
    x, y, z = GATE

    def gate(exact, extra=""):
        s.setup(f"?{END}setblock {x} {y} {z} air",
                f"{END}setblock {x} {y} {z} end_gateway{{exit_portal:[I;300,80,0]{',ExactTeleport:1b' if exact else ''}{extra}}}")

    def token(name, kind="item", extra='Item:{id:"minecraft:apple",count:1},Age:-32768s', dy=.2):
        s.setup(f"{END}summon {kind} {x + .5} {y + dy} {z + .5} {{NoGravity:1b,Tags:[token,{name}]{',' + extra if extra else ''}}}")

    def landing(blocks):
        s.setup("?kill @e[tag=token]")
        for (dx, h, dz), block in blocks:
            s.setup(f"{END}setblock {300 + dx} {h} {dz} {block}")
        gate(False)
        token("lone")
        s.step(4)
        seen = body(s, "@e[tag=lone,limit=1]", "Pos Motion PortalCooldown", optional=True)
        links = data(s.ask(f"{END}data get block {x} {y} {z} exit_portal"), optional=True)
        for (dx, h, dz), _ in blocks:
            s.setup(f"?{END}setblock {300 + dx} {h} {dz} air")
        return {"at": seen, "exit": links, "built": [[300 + dx, h, dz, block] for (dx, h, dz), block in blocks]}

    stone = "end_stone"
    context.case("nothing below", lambda: landing([]))
    for d in (1, 2, 3, 4, 5, 6, 7, 8, 9, 15, 16, 17):
        for name, offset in (("east", (d, 70, 0)), ("west", (-d, 70, 0)), ("corner", (d, 70, d))):
            context.case(f"one block {name} {d}", lambda: landing([(offset, stone)]))
    for h in (0, 1, 30, 79, 80, 81, 90, 120, 127, 128, 140, 191):
        context.case(f"one block at height {h}", lambda: landing([((2, h, 1), stone)]))
    for name, blocks in {
            "higher of two": [((3, 70, 0), stone), ((-3, 75, 0), stone)], "higher farther": [((1, 70, 0), stone), ((5, 71, 5), stone)],
            "equal east west": [((3, 70, 0), stone), ((-3, 70, 0), stone)], "equal south north": [((0, 70, 3), stone), ((0, 70, -3), stone)],
            "equal near far": [((1, 70, 1), stone), ((4, 70, 4), stone)], "equal corners": [((4, 70, -4), stone), ((-4, 70, 4), stone)],
            "above its own exit": [((0, 100, 0), stone), ((2, 70, 0), stone)], "under its own exit": [((0, 79, 0), stone), ((2, 70, 0), stone)],
            "own column and equal": [((0, 70, 0), stone), ((2, 70, 0), stone)],
            "one block of air above": [((2, 75, 0), stone), ((2, 77, 0), stone), ((-2, 70, 0), stone)],
            "covered": [((2, 75, 0), stone), ((2, 76, 0), stone), ((-2, 70, 0), stone)],
            "two of air above": [((2, 75, 0), stone), ((2, 78, 0), "bedrock"), ((-2, 70, 0), stone)]}.items():
        context.case(name, lambda: landing(blocks))
    for lid in ("bedrock", "stone_slab[type=bottom]", "white_carpet", "water", "short_grass", "oak_fence", "end_gateway"):
        for h in (76, 77, 78):
            context.case(f"{lid} at {h} over 75", lambda: landing([((2, 75, 0), stone), ((2, h, 0), lid), ((-2, 70, 0), stone)]))
    for block in ("bedrock", "obsidian", "glass", "oak_leaves", "stone_slab[type=bottom]", "stone_slab[type=top]", "water", "lava", "white_carpet",
                  "oak_fence", "chorus_plant", "chest", "ice", "magma_block", "cobweb", "end_gateway", "iron_bars", "snow[layers=8]", "farmland", "soul_sand"):
        context.case(f"on {block}", lambda: landing([((2, 75, 0), block), ((-2, 70, 0), stone)]))
        context.case(f"only {block}", lambda: landing([((2, 75, 0), block)]))

    s.setup(f"{END}fill 295 79 -5 305 79 5 end_stone")

    def waiting(names, extra="", kinds=None):
        s.setup("?kill @e[tag=token]")
        s.step(45)
        gate(True, extra)
        for name in names:
            token(name, *(kinds or {}).get(name, ()))

        def read(t):
            there = s.answers([f"{END}execute if entity @e[tag={name},x=300,y=80,z=0,distance=..9]" for name in names], asking=True)
            return {"gone": [name for name, row in zip(names, there) if passed(row)],
                    "age": data(s.ask(f"{END}data get block {x} {y} {z} Age"), optional=True)}
        return samples(s, 50, read)

    context.case("two items", lambda: waiting(["a", "b"]))
    context.case("four items, old gateway", lambda: waiting(["a", "b", "c", "d"], ",Age:300L"))
    context.case("old enough to pulse", lambda: waiting(["a", "b"], ",Age:2390L"))
    context.case("mixed", lambda: waiting(["pig", "item", "cart"], "", {"pig": ("pig", "NoAI:1b"), "cart": ("minecart", "")}))

    alice, bob = s.join("alice"), s.join("bob")
    s.setup(f"{END}fill 106 89 -4 114 89 4 obsidian", f"{END}tp bob 104.5 92 0.5", "gamemode spectator bob")

    def player(seat, second):
        s.setup("?kill @e[tag=token]", "?ride alice dismount", f"{END}tp alice 113.5 90 3.5 20 10", "gamemode survival alice")
        s.step(45)
        gate(True)
        if seat:
            s.setup(f"{END}summon {seat} 113.5 90 3.5 {{Tags:[token,seat]}}", "ride alice mount @e[tag=seat,limit=1]")
            s.step(3)
        for c in (alice, bob):
            c.rows()
        s.setup(f"{END}tp {'@e[tag=seat,limit=1]' if seat else 'alice'} {x + .5} {y} {z + .5}")
        if second:
            token("late")

        def read(t):
            return [body(s, "alice", "Pos Rotation Motion PortalCooldown Health"), body(s, "@e[tag=seat,limit=1]", "Pos Motion PortalCooldown", optional=True),
                    body(s, "@e[tag=late,limit=1]", "Pos", optional=True),
                    [packets(context, c.rows(), ("position", "respawn", "spawn_entity", "entity_teleport", "entity_destroy", "set_passengers", "block_action", "sound_effect"))
                     for c in (alice, bob)]]
        return samples(s, 8, read)
    for seat in (None, "oak_boat", "minecart"):
        for second in (False, True):
            context.case(f"player {'in ' + seat if seat else 'on foot'}{' before an item' if second else ''}", lambda: player(seat, second))
