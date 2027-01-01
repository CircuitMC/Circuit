# SPDX-License-Identifier: AGPL-3.0-only
"""Breaks of turtle eggs under a player, and falls on slime while sneaking and into lava.

Players also live through the turns of a stopped world, so the turns are counted with the
play_time statistic. A row of eggs is the turns lived on the eggs and the breaks heard.
Breaks are random, so compare rates. The slime cases ask the server whether it takes the
player for sneaking before and after the landing. The lava rows are depth, height, turns
lived in the lava, damage and the moves in the lava, of a fall with Fire Resistance.
"""
from probekit.survival import Trial, move

SNEAKING = ('execute as alice if predicate {condition:"minecraft:entity_properties",entity:"this",'
            'predicate:{flags:{is_sneaking:true}}}')


def run(context):
    server = context.server
    trial = Trial(context, "alice", rate=200)
    alice = trial.players["alice"]
    server.setup("gamerule naturalRegeneration false", "scoreboard objectives add lived minecraft.custom:minecraft.play_time")

    def lived():
        return int(server.ask("scoreboard players get alice lived")[0].split(" has ")[1].split()[0])

    place = ("?fill -3 -61 -3 3 -50 3 air", "fill -3 -61 -3 3 -61 3 sand", "fill -1 -60 -1 1 -60 1 turtle_egg[eggs=4]")

    def steps(how, turns=600):
        server.setup(*place, "tp alice 0.5 -59.5625 0.5 0 0")
        server.step(2)
        trial.events()
        heard, before, spent = 0, lived(), 0
        for turn in range(turns):
            if how == "still":
                alice.batch(move(.5, -59.5625, .5, True))
            elif how == "walking":
                alice.batch(move(.5 + turn % 2 * .2, -59.5625, .5, True))
            elif how == "two moves":
                alice.batch(move(.7, -59.5625, .5, True), move(.5, -59.5625, .5, True))
            elif how == "in the air":
                alice.batch(move(.5, -59.5, .5, False))
            server.step(1)
            count = sum(e[0] == "sound_effect" and e[1]["sound"].startswith("entity.turtle.egg_break") for e in trial.events("alice")["alice"])
            heard += count
            if count:
                spent += lived() - before
                server.setup(place[-1])
                before = lived()
        return [spent + lived() - before, heard]

    for how in ("silent", "still", "walking", "two moves", "in the air"):
        context.case(f"eggs, {how}", lambda: steps(how))

    def slime(sneak, height):
        server.setup("?fill -3 -61 -3 3 -30 3 air", "setblock 0 -60 0 slime_block", f"tp alice 0.5 {-59 + height} 0.5 0 0",
                     "effect give alice instant_health 1 9")
        server.step(25)
        alice.sneak(sneak)
        alice.batch(move(.5, -59 + height, .5))
        server.step(1)
        rows = ["Test passed" in "".join(server.ask(SNEAKING))]
        y = height
        while y > 0:
            y = 0 if y < .95 else y - .9
            alice.batch(move(.5, -59 + y, .5, y == 0))
            server.step(1)
        rows += ["Test passed" in "".join(server.ask(SNEAKING)), trial.data("alice", ("Health",))["Health"]]
        alice.sneak(False)
        return rows

    for sneak in (False, True):
        context.case(f"slime, sneaking {sneak}", lambda: [slime(sneak, h) for h in (6, 12)])

    def lava(depth, height, together=False):
        server.setup("?fill -3 -61 -3 3 -10 3 air", "fill -2 -61 -2 2 -56 2 stone", f"fill 0 -61 0 0 {-56 - depth} 0 stone",
                     *([f"fill 0 {-55 - depth} 0 0 -56 0 lava"] if depth else []), f"tp alice 0.5 {-55 + height} 0.5 0 0",
                     "effect give alice fire_resistance 60", "effect give alice instant_health 1 9")
        server.step(25)
        alice.batch(move(.5, -55 + height, .5))
        server.step(1)
        y, floor, inside, entered = -55 + height, -55 - depth, 0, None
        while y > floor:
            y = floor if y - floor < .95 else y - .9
            if y < -55.2 and entered is None:
                entered = lived()
            alice.batch(move(.5, y, .5, y == floor))
            inside += y < -55.2
            if not together or y > -54:
                server.step(1)
        spent = lived() - entered if depth else 0
        server.step(1)
        return [depth, height, spent, 20 - trial.data("alice", ("Health",))["Health"], inside]

    context.case("falls into lava", lambda: [lava(d, h) for d in range(5) for h in (9.3, 17.4)])
    context.case("falls into lava at once", lambda: [lava(d, h, True) for d in (1, 2, 4) for h in (9.3, 17.4, 40) for _ in range(3)])
