# SPDX-License-Identifier: AGPL-3.0-only
"""A player with a base of the scale attribute. Each case is one scale and one question.

"gaps": the height of a corridor and where the server left the player after walking in.
"eyes": layers of water and the air left after a second. "choking": the height of a stone
layer two blocks wide and the damage in it. "digging": heights of blocks three cells ahead
that a creative player broke. "plates": distance of the feet from the cell of a plate and
whether it is down. "pickup": distance of an item and whether it was taken.
"""
from probekit.survival import Trial, move, passed

SCALES = (.0625, .25, .5, 1, 1.7, 3, 16)


def run(context):
    server = context.server
    trial = Trial(context, "alice", rate=100)
    alice = trial.players["alice"]
    server.setup("gamerule naturalRegeneration false")

    def reset(scale, mode="survival"):
        server.setup("?kill @e[type=!player]", f"gamemode {mode} alice", "?fill -4 -60 -4 4 -28 8 air", "?clear alice",
                     "?effect clear alice", "tp alice 0.5 -60 0.5 0 0", "effect give alice instant_health 1 9",
                     f"attribute alice scale base set {scale}")
        server.step(25)
        alice.batch(move(.5, -60, .5, True))
        server.step(2)
        trial.events()

    def health():
        return trial.data("alice", ("Health",))["Health"]

    def gaps(scale, sneak):
        rows = []
        for height in (1, 2, 3):
            reset(scale)
            server.setup(f"fill -3 {-60 + height} 2 3 {-58 + height} 6 stone")
            alice.sneak(sneak)
            server.step(1)
            for i in range(1, 11):
                alice.batch(move(.5, -60, .5 + .3 * i, True))
                server.step(1)
            at = trial.data("alice", ("Pos",))["Pos"]
            rows.append([height, [round(v, 3) for v in at], len([e for e in trial.events("alice")["alice"] if e[0] == "position"])])
            alice.sneak(False)
        return rows

    def eyes(scale):
        rows = []
        for depth in (1, 2, 3, 5, 6):
            reset(scale)
            server.setup("fill -2 -60 -2 2 -28 2 glass hollow", f"fill -1 -60 -1 1 {-61 + depth} 1 water")
            server.step(20)
            alice.batch(move(.5, -60, .5, True))
            rows.append([depth, trial.data("alice", ("Air",))["Air"] < 295])
        return rows

    def choking(scale):
        rows = []
        for height in range(0, 7):
            reset(scale)
            server.setup(f"fill -1 {-60 + height} -1 1 {-60 + height} 1 stone")
            server.step(25)
            rows.append([height, 20 - health() > 0])
        return rows

    def digging(scale):
        reset(scale, "creative")
        server.setup("fill 0 -60 3 0 -28 3 dirt")
        broken = []
        for y in range(-60, -27):
            alice.batch(["block_dig", {"status": 0, "location": {"x": 0, "y": y, "z": 3}, "face": 2, "sequence": 0}])
            server.step(1)
            if passed(server.ask(f"execute if block 0 {y} 3 air")):
                broken.append(y + 60)
        return broken

    def plates(scale):
        rows = []
        for gap in (-.1, .01, .05, .1, .2, .28, .32, .6, .88, .92):
            reset(scale)
            server.setup("setblock 0 -60 2 stone_pressure_plate")
            alice.batch(move(.5, -60, 2.0625 - gap, True))
            server.step(3)
            rows.append([gap, passed(server.ask("execute if block 0 -60 2 stone_pressure_plate[powered=true]"))])
        return rows

    def pickup(scale):
        rows = []
        for along, up in ((1, 0), (1.2, 0), (1.3, 0), (1.5, 0), (2, 0), (2.6, 0), (0, 1), (0, 2), (0, 2.4), (0, 3.7), (0, 5.8)):
            reset(scale)
            server.setup(f'summon item 0.5 {-60 + up} {.5 + along} {{Item:{{id:"minecraft:stick",count:1}},NoGravity:1b,PickupDelay:0s}}')
            server.step(3)
            rows.append([along, up, not trial.entities("item", ("Pos",))])
        return rows

    def falling(scale):
        rows = []
        for height in (4.5, 11):
            reset(scale)
            server.setup(f"tp alice 0.5 {-60 + height} 0.5")
            server.step(2)
            y = height
            alice.batch(move(.5, -60 + y, .5))
            while y > 0:
                y = max(0, y - .9)
                alice.batch(move(.5, -60 + y, .5, y == 0))
                server.step(1)
            rows.append([height, 20 - health()])
        return rows

    for scale in SCALES:
        context.case(f"gaps at {scale}", lambda: gaps(scale, False))
        context.case(f"eyes at {scale}", lambda: eyes(scale))
        context.case(f"choking at {scale}", lambda: choking(scale))
        context.case(f"digging at {scale}", lambda: digging(scale))
        context.case(f"plates at {scale}", lambda: plates(scale))
        context.case(f"pickup at {scale}", lambda: pickup(scale))
        context.case(f"falls at {scale}", lambda: falling(scale))
    for scale in (.5, 1, 1.7):
        context.case(f"gaps sneaking at {scale}", lambda: gaps(scale, True))
