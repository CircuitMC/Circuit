# SPDX-License-Identifier: AGPL-3.0-only
"""A new passenger list distinguishes pickup from a push. Compare authoritative
motion with driver corrections and the bystander's rocking metadata at each step.
A release before a change in dimension belongs to the column. A release afterwards
belongs to transfer. Seed 1729, one copy per load and obstacle, plus open water.
"""
from probekit import ProbeError
from probekit.film import Film, tagged
from probekit.scene import BODY, HEARD, RIDING, load, packets, passed, portal, vehicle
from probekit.stage import Stage


def prepare(context):
    context.film = Film(context.server, players={"alice": "Pos Dimension PortalCooldown"})


def run(context):
    s = context.server
    s.setup("tick rate 100")
    stage = Stage(context, "alice", "bob")
    alice, bob = stage.players.values()

    def trial(target=None, rear=False, base=None, occupied=True, travel=False):
        stage.clear((.5, -3.5), (4.5, 1.5))
        s.setup("gamemode spectator bob", "fill -3 -60 -2 3 -56 8 glass",
                "fill -2 -59 -1 2 -57 7 water", "fill -2 -56 -1 2 -56 7 air",
                "tp alice 0.5 -56 -2.5 0 0", "tp bob 4.5 -54 1.5")
        if base:
            s.setup(f"fill -1 -60 0 1 -60 2 {base}")
            s.step(60)
            if not passed(s.ask("execute if block 0 -57 1 bubble_column")):
                raise ProbeError("column never reached the surface")
        s.setup("summon oak_boat .5 -56.4 1.5 {Tags:[hull],Rotation:[0f,0f]}")
        if target:
            s.setup(f"summon {target} .5 -56.4 5.5 {{Tags:[other],NoAI:1b,NoGravity:1b}}")
        if rear:
            s.setup("summon chicken 2.5 -56 2.5 {Tags:[bird],NoAI:1b}")
        s.step(1)   # Circuit finds a body one tick after it was summoned
        if occupied:
            s.setup("ride alice mount @e[tag=hull,limit=1]")
        if rear:
            s.setup("ride @e[tag=bird,limit=1] mount @e[tag=hull,limit=1]")

        def act(t):
            told = {"driver": packets(context, alice.rows(), RIDING), "observer": packets(context, bob.rows(), RIDING + HEARD)}
            if travel and t == 65:
                s.setup(*portal(-2, -57, 1, size=6))
            if not base and 0 < t <= 20:
                vehicle(alice, .5, -56.4, 1.5 + t * .22, paddle=True)
            return told
        return context.film.follow(96 if base else 25, act, lambda rows: tagged(rows, BODY))

    for rear in (False, True):
        for target in (None, "cow", "oak_boat", "minecart"):
            context.case(f"towards {target or 'water'}, rear {'full' if rear else 'empty'}", lambda: trial(target, rear))
    for base in ("soul_sand", "magma_block"):
        for occupied in (False, True):
            context.case(f"{base}, {'ridden' if occupied else 'empty'}", lambda: trial(base=base, occupied=occupied))

    def column(passenger, west, east):
        """A cow in the boat, and columns of both kinds below it."""
        stage.clear((.5, -3.5), (4.5, 1.5))
        s.setup("gamemode spectator bob", "fill -3 -60 -2 3 -56 8 glass", "fill -2 -59 -1 2 -57 7 water", "fill -2 -56 -1 2 -56 7 air",
                "tp alice 0.5 -56 -2.5 0 0", "tp bob 4.5 -54 1.5", f"fill -1 -60 0 0 -60 2 {west}", f"fill 1 -60 0 1 -60 2 {east}")
        s.step(60)
        cow = ",Passengers:[{id:cow,NoAI:1b,Tags:[cow]}]" if passenger else ""
        s.setup(f"summon oak_boat .5 -56.4 1.5 {{Tags:[hull]{cow}}}")
        return context.film.follow(66, lambda t: {"observer": packets(context, bob.rows(), RIDING + HEARD)}, lambda rows: tagged(rows, BODY))
    for base in ("soul_sand", "magma_block"):
        context.case(f"{base}, a cow on board", lambda: column(True, base, base))
    for pair in (("soul_sand", "magma_block"), ("magma_block", "soul_sand"), ("soul_sand", "stone"), ("stone", "magma_block")):
        context.case(f"{pair[0]} west and {pair[1]} east", lambda: column(False, *pair))
    load(s, "the_nether", -16, -16, 15, 15)
    s.setup("execute in minecraft:the_nether run fill -5 63 -4 10 73 6 air", *portal(-2, 64, 0, "the_nether", 6))
    for base in ("soul_sand", "magma_block"):
        context.case(f"{base} to portal", lambda: trial(base=base, travel=True))
