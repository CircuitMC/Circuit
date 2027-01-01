# SPDX-License-Identifier: AGPL-3.0-only
"""Compare the first and last ticking column to the sent and forgotten columns.
A boundary following the second walker after the first leaves is a union of
tickets. Compare new ground, return visits and a survival companion to separate
generation from retention. Seed 1729. Both signs, two directions, two observers.
"""
from probekit.scene import body, data, passed, samples

CHUNKS = ("map_chunk", "level_chunk_with_light", "unload_chunk", "update_view_position")


def seen(client):
    return [[name, {k: v for k, v in p.items() if k in ("chunkX", "chunkZ", "x", "z", "chunkPos", "pos")}]
            for way, name, p in client.rows() if way == "rx" and name in CHUNKS]


def run(context):
    s = context.server
    s.setup("tick rate 100")
    alice = s.join("alice", want=CHUNKS)
    bob = s.join("bob", want=CHUNKS)
    s.step(5)

    def walk(sign, reverse):
        # Build with temporary tickets, remove them well before the walk. Only
        # observe block entities behind a positive loaded test.
        columns = [sign * 16 * distance + 4 for distance in range(2, 7)]
        s.load(min(columns), 0, max(columns), 15)
        start = sign * (16.75 if reverse else 15.25)
        s.setup(f"tp alice {start} -60 1.5", f"tp bob {-sign*32+.5} -60 1.5", "?kill @e[type=!player]")
        for c in (alice, bob):
            c.look(0, 0)
        s.setup("forceload remove all")
        s.step(300)
        # Give the loaded ones a new pulse immediately before the crossing.
        for x in columns:
            if passed(s.ask(f"execute if loaded {x} -60 0")):
                s.setup(f"?setblock {x} -60 4 air", f"?setblock {x} -61 4 stone", f"?setblock {x-1} -60 4 air",
                        f"setblock {x} -60 4 repeater[facing=west,delay=3]", f"setblock {x-1} -60 4 redstone_block",
                        f"?setblock {x} -62 8 stone", f"setblock {x} -62 8 chest", f"?setblock {x} -61 8 stone",
                        f'setblock {x} -61 8 hopper{{TransferCooldown:6,Items:[{{Slot:0b,id:"minecraft:stick",count:12}}]}}',
                        f"summon pig {x}.5 -45 10.5 {{NoAI:1b,Tags:[walk{x}]}}")
        for c in (alice, bob):
            seen(c)

        def read(t):
            if t < 7:
                alice.send("position", x=start + sign * (-1 if reverse else 1) * t * .25, y=-60, z=1.5,
                           flags={"onGround": True, "hasHorizontalCollision": False})
                alice.request(op="settle")
            result = {"pos": body(s, "alice", "Pos"), "alice": seen(alice), "bob": seen(bob)}
            for x in columns:
                if passed(s.ask(f"execute if loaded {x} -60 0")):
                    answers = s.answers([f"execute if block {x} -60 4 repeater[powered=true]",
                                         f"data get block {x} -62 8 Items", f"data get entity @e[tag=walk{x},limit=1] Pos"], asking=True)
                    result[str(x)] = [passed(answers[0]), data(answers[1], True), data(answers[2], True)]
            return result
        return samples(s, 22, read)
    for sign in (-1, 1):
        for reverse in (False, True):
            context.case(f"edge {sign*16}, {'return' if reverse else 'out'}", lambda: walk(sign, reverse))
    bob.quit()
    s.setup("gamemode spectator alice")

    def tour(on):
        s.rules(spectator_chunks=on)
        x = 1024 if on else -1024

        def check(t):
            return {"alice": seen(alice), "loaded": [passed(row) for row in s.answers(
                [f"execute if loaded {x+16*i} 0 0" for i in range(-5, 6)], asking=True)]}

        def go(client, place):
            s.setup(f"tp {client.name} {place}.5 -60 0.5")
            client.look(0, 0)
            client.request(op="settle")
        go(alice, x)
        first = samples(s, 30, check)
        companion = s.join("bob")
        go(companion, x)
        together = samples(s, 30, check)
        companion.quit()
        alone = samples(s, 30, check)
        go(alice, 0)
        s.step(300)
        away = check(0)
        go(alice, x)
        return {"first": first, "together": together, "alone": alone, "away": away, "again": samples(s, 30, check)}
    for on in (False, True):
        context.case(f"spectator generation {on}", lambda: tour(on))
