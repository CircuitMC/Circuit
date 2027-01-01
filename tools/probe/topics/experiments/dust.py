# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 1729. Eight trials for each of four on/off orders. A fixed winner
tied to the source or chunk suggests a deterministic order, variation for
identical inputs calls for a random choice. Record packet order and observer
and piston pulses. Coalesced updates cannot expose intra-tick writes or count
hidden level RNG calls. Recheck power when the eastern side is loaded again.
"""
from probekit.scene import HEARD, packets, passed, samples

WATCH = HEARD + ("block_change", "multi_block_change", "tile_entity_data")


def run(context):
    s = context.server
    s.setup("tick rate 100", "fill 12 -60 8 18 -60 8 redstone_wire", "fill 15 -60 5 15 -60 11 redstone_wire",
            "setblock 16 -60 8 stone", "setblock 16 -59 8 redstone_wire",
            "setblock 15 -60 4 observer[facing=south]", "setblock 15 -60 12 observer[facing=north]",
            "setblock 15 -60 3 piston[facing=east]", "setblock 15 -60 13 piston[facing=east]",
            "setblock 16 -60 3 slime_block", "setblock 16 -60 13 slime_block")
    viewer = s.join("alice")
    s.setup("tp alice 15 -55 6")
    s.step(20)
    viewer.rows()

    def power(x, block):
        return f"?setblock {x} -60 8 {block}"

    def inspect(t):
        commands = [f"execute if block 15 -60 {z} {block}" for z, block in (
            (3, "piston[extended=true]"), (4, "observer[powered=true]"), (12, "observer[powered=true]"),
            (13, "piston[extended=true]"), (8, "redstone_wire[power=0]"))]
        return [packets(context, viewer.rows(), WATCH), [passed(r) for r in s.answers(commands, asking=True)]]

    def trial(on, off):
        s.setup(*(power(x, "redstone_block") for x in on))
        up = samples(s, 8, inspect)
        s.setup(*(power(x, "air") for x in off))
        return [up, samples(s, 10, inspect)]

    for on in ((11, 19), (19, 11)):
        for off in ((11, 19), (19, 11)):
            context.case(f"start {on[0]} stop {off[0]}", lambda: [trial(on, off) for _ in range(8)])

    def border():
        s.setup(power(11, "redstone_block"), power(19, "redstone_block"))
        s.step(10)
        viewer.quit()
        s.setup("forceload remove all", "forceload add -32 0")
        s.step(350)

        def state(t):
            here, there = [passed(r) for r in s.answers([f"execute if loaded {x} -60 8" for x in (15, 16)], asking=True)]
            return [here, there, [p for p, row in enumerate(s.answers(
                [f"execute if block 15 -60 8 redstone_wire[power={i}]" for i in range(16)], asking=True))
                                  if passed(row)] if here else []]
        before = state(0)
        s.setup(power(11, "air"))
        off = samples(s, 8, state)
        s.load(0, 0, 31, 15)
        back = samples(s, 10, state)
        s.setup(power(19, "air"))
        return [before, off, back, samples(s, 10, state)]
    context.case("neighbor removed", border)
