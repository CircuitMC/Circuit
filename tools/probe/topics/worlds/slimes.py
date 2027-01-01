# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718, eight 1200-turn windows per setting. In each signed pair the east chunk tests
positive in Circuit's slime_chunk, the west one negative. Births on both or neither at 39 call
for checking the private seed with more draws. Births at 40 would move the height boundary.
Compare swamp feet at 50/51/69/70 under full and new moons and above light seven. Only count
natural first sightings on the raised stone. Clear split children before each new window.
"""
from probekit import field, population


def prepare(context):
    population.prepare(context, ("slime", "zombie", "skeleton", "creeper", "spider", "witch", "enderman", "bogged"),
                       biomes=("plains", "swamp"), floors=("stone", "glass"), light=True)


def run(context):
    s = context.server
    alice = s.join("alice")
    s.setup("tick rate 1000", "gamemode creative alice")

    def test(x, z, y, day, lit=False):
        s.setup("forceload remove all", f"time set {day}")
        s.load(x - 64, z - 16, x + 31, z + 31)
        s.setup(f"?fill {x-16} 38 {z} {x+15} 74 {z+15} air", f"?setblock {x-48} {y-1} {z+8} glass",
                f"tp alice {x-47.5} {y} {z+8.5}", f"fill {x-16} {y-1} {z} {x+15} {y-1} {z+15} stone")
        if y >= 50:
            s.setup(f"?fillbiome {x-16} 46 {z} {x+15} 74 {z+15} swamp")
        if lit:
            s.setup(f"fill {x-16} {y+4} {z} {x+15} {y+4} {z+15} light[level=15]")
        alice.look(0, 0)
        found = []
        for _ in range(8):
            s.setup("difficulty peaceful")
            s.step(25)
            field.clear(s)
            s.setup("difficulty hard")
            found.append(population.census(context, 1200))
        return found

    for x, z in ((-1439776, 1440000), (1440256, -1440000)):
        for y in (39, 40):
            context.case(f"east chunk {x//16} {z//16} y{y}", lambda: test(x, z, y, 6000))
    for y in (50, 51, 69, 70):
        for day, lit in ((18000, False), (114000, False), (18000, True)):
            context.case(f"swamp y{y} time {day} light {lit}", lambda: test(800, 800, y, day, lit))
