# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 543209. Eight 300-turn windows per surface and light in a Nether-type dimension. Compare
births on lava with dry ground and nether bricks inside and outside a fortress. An override only
on the marked piece points to structure membership. A light cutoff on one species alone belongs
to its habitat. Use the observed light and structure flag, excluding births outside the platform.
"""
from probekit import field, population

DIMENSION = "field:inferno"


def prepare(context):
    # The isolated fortress of tests/view/fortress_cases.cpp. Verify piece membership at each birth.
    pool = (("blaze", 10, 2, 3), ("zombified_piglin", 5, 4, 4), ("wither_skeleton", 8, 5, 5),
            ("skeleton", 2, 5, 5), ("magma_cube", 3, 4, 4))
    files = {
        "data/field/dimension/inferno.json": {"type": "minecraft:the_nether", "generator": {
            "type": "minecraft:noise", "settings": DIMENSION,
            "biome_source": {"type": "minecraft:fixed", "biome": "minecraft:nether_wastes"}}},
        "data/field/worldgen/noise_settings/inferno.json": population.noise(0, "netherrack", 0, True),
        "worldgen/structure:field/keep.json": {"type": "minecraft:fortress", "step": "underground_decoration",
            "biomes": ["minecraft:nether_wastes"], "spawn_overrides": {"monster": {"bounding_box": "piece",
            "spawns": [{"type": f"minecraft:{kind}", "weight": weight, "minCount": low, "maxCount": high}
                       for kind, weight, low, high in pool]}}},
        "data/field/worldgen/structure_set/keep.json": {"structures": [{"structure": "field:keep", "weight": 1}],
            "placement": {"type": "minecraft:random_spread", "spacing": 30, "separation": 29, "salt": 94251327}},
        "predicate:field/inside.json": {"condition": "minecraft:location_check", "predicate": {"structures": "field:keep"}}}
    population.prepare(context, population.NETHER, biomes=("nether_wastes", "crimson_forest"),
                       floors=("nether_bricks", "netherrack", "crimson_nylium", "lava"), light=True, files=files,
                       extra=("execute store success storage field:tmp r.inside byte 1 if predicate field:inside",))


def run(context):
    s = context.server
    alice = s.join("alice")
    s.setup("tick rate 500", "gamemode creative alice")
    prefix = f"execute in {DIMENSION} run "

    def site(x, biome, floor, level):
        population.load(s, DIMENSION, x - 48, -16, 6, 4)
        # Place light four blocks above the feet so the light blocks cannot take up standing room.
        s.setup("?" + prefix + f"setblock {x-30} 62 10 glass", prefix + f"tp alice {x-29.5} 63 10.5",
                "?" + prefix + f"fill {x} 60 2 {x+18} 70 20 air",
                "?" + prefix + f"fillbiome {x} 60 2 {x+18} 70 20 {biome}")
        if floor == "lava":
            s.setup(prefix + f"fill {x-1} 60 1 {x+19} 62 21 glass")
        s.setup(prefix + f"fill {x} 61 2 {x+18} 62 20 {floor}")
        if level:
            s.setup(prefix + f"fill {x} 67 2 {x+18} 67 20 light[level={level+4}]")
        alice.look(0, 0)
        s.step(20)
        result = []
        for _ in range(8):
            field.clear(s)
            result.append(population.census(context, 300))
        s.setup(prefix + "forceload remove all")
        return result

    for x, biome, floor in ((642, "nether_wastes", "netherrack"), (642, "crimson_forest", "crimson_nylium"),
                            (642, "nether_wastes", "nether_bricks"), (2, "nether_wastes", "nether_bricks"),
                            (642, "nether_wastes", "lava")):
        for level in ((0,) if floor == "lava" else (0, 7, 8, 11)):
            context.case(f"{biome} {floor} x{x} light {level}", lambda: site(x, biome, floor, level))
