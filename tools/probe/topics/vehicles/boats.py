# SPDX-License-Identifier: AGPL-3.0-only
"""A new passenger list distinguishes pickup from a push. Compare authoritative
motion with driver corrections and the bystander's rocking metadata at each step.
A release before a change in dimension belongs to the column. A release afterwards
belongs to transfer. Seed 1729, one copy per load and obstacle, plus open water.
"""
from probekit import ProbeError
from probekit.scene import RIDING, body, load, packets, passed, portal, samples, vehicle
from probekit.stage import Stage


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
        hull = stage.summon("oak_boat", .5, -56.4, 1.5, "Rotation:[0f,0f]")
        other = None
        if target:
            other = stage.summon(target, .5, -56.4, 5.5, "NoAI:1b,NoGravity:1b")
        if occupied:
            s.setup(f"ride alice mount {hull}")
        if rear:
            bird = stage.summon("chicken", 2.5, -56, 2.5, "NoAI:1b")
            s.setup(f"ride {bird} mount {hull}")

        def read(t):
            state = {"boat": body(s, hull, optional=True), "alice": body(s, "alice", "Pos Dimension PortalCooldown"),
                     "driver": packets(context, alice.rows(), RIDING), "observer": packets(context, bob.rows(), RIDING)}
            if other:
                state["obstacle"] = body(s, other)
            if travel and t == 65:
                s.setup(*portal(-2, -57, 1, size=6))
            if not base and 0 < t <= 20:
                vehicle(alice, .5, -56.4, 1.5 + t * .22, paddle=True)
            return state
        return samples(s, 96 if base else 25, read)

    for rear in (False, True):
        for target in (None, "cow", "oak_boat", "minecart"):
            context.case(f"towards {target or 'water'}, rear {'full' if rear else 'empty'}", lambda: trial(target, rear))
    for base in ("soul_sand", "magma_block"):
        for occupied in (False, True):
            context.case(f"{base}, {'ridden' if occupied else 'empty'}", lambda: trial(base=base, occupied=occupied))
    load(s, "the_nether", -16, -16, 15, 15)
    s.setup("execute in minecraft:the_nether run fill -5 63 -4 10 73 6 air", *portal(-2, 64, 0, "the_nether", 6))
    for base in ("soul_sand", "magma_block"):
        context.case(f"{base} to portal", lambda: trial(base=base, travel=True))
