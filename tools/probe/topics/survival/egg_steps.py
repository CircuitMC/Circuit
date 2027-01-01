# SPDX-License-Identifier: AGPL-3.0-only
"""Turns until a turtle egg breaks under a player, and one fall on slime while sneaking.

A row of eggs is the number of turns, the breaks the player heard and the turns of the
first ones. Breaks are random, so compare rates. The slime cases ask the server whether it
takes the player for sneaking before and after the landing. The lava rows are depth,
height and damage of a fall with Fire Resistance, one move per turn.
"""
from probekit.survival import Trial, move, passed

SNEAKING = ('execute as alice if predicate {condition:"minecraft:entity_properties",entity:"this",'
            'predicate:{flags:{is_sneaking:true}}}')


def run(context):
    server = context.server
    trial = Trial(context, "alice", rate=200)
    alice = trial.players["alice"]
    server.setup("gamerule naturalRegeneration false")
    place = ("?fill -3 -61 -3 3 -50 3 air", "fill -3 -61 -3 3 -61 3 sand", "fill -1 -60 -1 1 -60 1 turtle_egg[eggs=4]")

    def steps(how, turns=600):
        server.setup(*place, "tp alice 0.5 -59.5625 0.5 0 0")
        server.step(2)
        trial.events()
        heard = []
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
            heard += [turn] * count
            if count:
                server.setup("fill -1 -60 -1 1 -60 1 air", place[-1])
        return [turns, len(heard), heard[:12]]

    for how in ("silent", "still", "walking", "two moves", "in the air"):
        context.case(f"eggs, {how}", lambda: steps(how))

    def slime(sneak, height):
        server.setup("?fill -3 -61 -3 3 -30 3 air", "setblock 0 -60 0 slime_block", f"tp alice 0.5 {-59 + height} 0.5 0 0",
                     "effect give alice instant_health 1 9")
        server.step(25)
        alice.sneak(sneak)
        alice.batch(move(.5, -59 + height, .5))
        server.step(1)
        rows = [passed(server.ask(SNEAKING))]
        y = height
        while y > 0:
            y = 0 if y < .95 else y - .9
            alice.batch(move(.5, -59 + y, .5, y == 0))
            server.step(1)
        rows += [passed(server.ask(SNEAKING)), trial.data("alice", ("Health",))["Health"]]
        alice.sneak(False)
        return rows

    for sneak in (False, True):
        context.case(f"slime, sneaking {sneak}", lambda: [slime(sneak, h) for h in (6, 12)])

    def lava(depth, height):
        server.setup("?fill -3 -61 -3 3 -30 3 air", "fill -2 -61 -2 2 -56 2 stone", f"fill 0 -61 0 0 {-56 - depth} 0 stone",
                     *([f"fill 0 {-55 - depth} 0 0 -56 0 lava"] if depth else []), f"tp alice 0.5 {-55 + height} 0.5 0 0",
                     "effect give alice fire_resistance 60", "effect give alice instant_health 1 9")
        server.step(25)
        alice.batch(move(.5, -55 + height, .5))
        server.step(1)
        y, floor = -55 + height, -55 - depth
        while y > floor:
            y = floor if y - floor < .95 else y - .9
            alice.batch(move(.5, y, .5, y == floor))
            server.step(1)
        return [depth, height, 20 - trial.data("alice", ("Health",))["Health"]]

    context.case("falls into lava", lambda: [lava(d, h) for d in range(5) for h in (9.3, 17.4)])
