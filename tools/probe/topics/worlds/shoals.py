# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718, eight fills per population and second-player distance. Lush caves permit tropical
fish outside the ordinary sea band. Compare the first school and the overshoot with 20 ordinary,
named, persistent or bucket-origin fish. A moving limit with overlap suggests an area cap. A new
school only beside the second player suggests a local one. Joins and departures split each run.
"""
from probekit import field, population


def prepare(context):
    population.prepare(context, population.FISH, biomes=("lush_caves",),
                       selector="@e[type=tropical_fish,tag=!counted,distance=..400]")


def run(context):
    s = context.server
    alice = s.join("alice")
    s.setup("tick rate 500", "difficulty peaceful", "gamemode creative alice", "tp alice 0 -50 0")
    for x in (0, 256):
        for left in (x - 48, x - 16, x + 16):
            s.setup(f"fill {left} -60 -48 {left+31} -54 47 water",
                    f"fillbiome {left} -61 -48 {left+31} -53 47 lush_caves")
    alice.look(0, 0)
    s.step(20)

    def survey(distance, prefill):
        field.clear(s)
        if prefill is not None:
            s.setup(*(f'summon tropical_fish {i-10}.5 -56 1.5 {{Tags:["prefill"],NoAI:1b{prefill}}}' for i in range(20)))
        before = population.census(context, 120)
        bob = s.join("bob")
        s.setup("gamemode creative bob", f"tp bob {distance} -50 0")
        bob.look(0, 0)
        together = population.census(context, 240)
        bob.quit()
        alone = population.census(context, 120)
        return {"alone": before, "together": together, "left": alone}

    name = context.version.text("School")
    for distance in (32, 256):
        for label, prefill in (("empty", None), ("plain", ""), ("name", f",CustomName:{name}"),
                               ("named persistent", f",CustomName:{name},PersistenceRequired:1b"), ("bucket", ",FromBucket:1b")):
            for i in range(8):
                context.case(f"{label} separation {distance} run {i}", lambda: survey(distance, prefill))
