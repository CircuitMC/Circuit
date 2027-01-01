# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 543209, two independent 8 by 8 areas per habitat with the same coordinates. Generate the
west or east half first. Compare initial groups at t=0 by column, biome and position. A reversal
effect would rule out a purely per-column seed. Check how much of the opposite half was already
loaded before its ticket. Later arrivals over 16 passive intervals measure
the separate live pass. The mixed area's common grass isolates the biome boundary from soil.
"""
from probekit import field, population

BIOMES = ("plains", "forest", "desert", "ocean")
AREAS = (*BIOMES, "boundary")


def prepare(context):
    files = {}
    for area in AREAS:
        ocean = area == "ocean"
        block = "stone" if ocean else "sand" if area == "desert" else "grass_block"
        files[f"data/field/worldgen/noise_settings/{area}.json"] = population.noise(49 if ocean else 64, block, 63)
        source = ({"type": "minecraft:checkerboard", "scale": 0, "biomes": [f"minecraft:{b}" for b in BIOMES]}
                  if area == "boundary" else {"type": "minecraft:fixed", "biome": f"minecraft:{area}"})
        for direction in ("west", "east"):
            files[f"data/field/dimension/{area}_{direction}.json"] = {
                "type": "minecraft:overworld", "generator": {"type": "minecraft:noise", "biome_source": source,
                                                            "settings": f"field:{area}"}}
    population.prepare(context, (*population.HERDS, *population.FISH), biomes=BIOMES, files=files,
                       floors=("grass_block", "sand", "water", "stone"),
                       selector="@e[type=!player,tag=!counted,x=640,y=-64,z=640,dx=127,dy=383,dz=127]")


def run(context):
    s = context.server
    alice = s.join("alice")
    s.setup("tick rate 500", "difficulty peaceful", "time set noon", "gamemode creative alice")

    def sweep(area, first):
        dimension = f"field:{area}_{first}"
        one, two = (640, 704) if first == "west" else (704, 640)
        population.load(s, dimension, one, 640, 4, 8)
        loaded = [[x, z] for x in range(two, two + 64, 16) for z in range(640, 768, 16)
                  if field.passed(s, f"loaded {x} 64 {z}", dimension)]
        population.load(s, dimension, two, 640, 4, 8)
        s.setup(f"execute in {dimension} run setblock 704 66 704 glass",
                f"execute in {dimension} run tp alice 704.5 67 704.5")
        alice.look(0, 0)
        # First sample precedes any turn with spawning enabled. Allow entity sections to arrive.
        initial = field.measure(context, 10)
        later = population.census(context, 6400)
        s.setup("execute in minecraft:overworld run tp alice 0 -60 0", f"execute in {dimension} run forceload remove all")
        alice.look(0, 0)
        s.step(20)
        return {"already loaded": loaded, "generated": initial, "live": later}

    for area in AREAS:
        for direction in ("west", "east"):
            context.case(f"{area} {direction} first", lambda: sweep(area, direction))
