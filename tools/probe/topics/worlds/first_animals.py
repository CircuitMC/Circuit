# SPDX-License-Identifier: AGPL-3.0-only
"""Animals that come with new columns, with and without `disable_mob_generation`, in two levels that differ in nothing else.

The levels are flat grass with one biome that is full of cows. Time stands still, so no animal of a later tick appears.
"""
import re

SIDE = 6      # columns to each side


def settings(disabled):
    ground = {"type": "minecraft:y_clamped_gradient", "from_y": 0, "to_y": 128, "from_value": 1, "to_value": -1}
    zero = ("barrier", "fluid_level_floodedness", "fluid_level_spread", "lava", "temperature", "vegetation", "continents", "erosion", "depth", "ridges",
            "initial_density_without_jaggedness", "vein_toggle", "vein_ridged", "vein_gap")
    return {"disable_mob_generation": disabled, "aquifers_enabled": False, "ore_veins_enabled": False, "legacy_random_source": False, "sea_level": -64,
            "noise": {"height": 384, "min_y": -64, "size_horizontal": 1, "size_vertical": 2},
            "default_block": {"Name": "minecraft:grass_block", "Properties": {"snowy": "false"}}, "default_fluid": {"Name": "minecraft:water", "Properties": {"level": "0"}},
            "noise_router": {**{name: 0 for name in zero}, "final_density": ground},
            "surface_rule": {"type": "minecraft:sequence", "sequence": []}, "spawn_target": []}


def prepare(context):
    level = lambda name: {"type": "minecraft:overworld", "generator": {"type": "minecraft:noise", "settings": f"t:{name}", "biome_source": {"type": "minecraft:fixed", "biome": "t:cows"}}}
    biome = {"has_precipitation": False, "temperature": 0.55, "downfall": 0.35, "creature_spawn_probability": 0.6,
             "effects": {"fog_color": 12322104, "sky_color": 7988254, "water_color": 2126451, "water_fog_color": 1910341}, "carvers": [], "spawn_costs": {}, "features": [[] for _ in range(11)],
             "spawners": {"creature": [{"type": "minecraft:cow", "weight": 1, "minCount": 2, "maxCount": 4}], "monster": [{"type": "minecraft:zombie", "weight": 1, "minCount": 2, "maxCount": 4}],
                          "ambient": [{"type": "minecraft:bat", "weight": 1, "minCount": 2, "maxCount": 4}]}}
    context.server.pack("levels", {"data/t/dimension/with.json": level("with"), "data/t/dimension/without.json": level("without"), "data/t/worldgen/biome/cows.json": biome,
                                   "data/t/worldgen/noise_settings/with.json": settings(False), "data/t/worldgen/noise_settings/without.json": settings(True)})


def run(context):
    server = context.server

    def animals(name, rule, far):
        server.setup(f"gamerule doMobSpawning {str(rule).lower()}")
        west, north = far * 16, 0
        server.setup(f"execute in t:{name} run forceload add {west} {north} {west + SIDE * 16 - 1} {north + SIDE * 16 - 1}")
        for _ in range(600):
            loaded = server.answers([f"execute in t:{name} if loaded {west + x * 16} 0 {north + z * 16}" for x in range(SIDE) for z in range(SIDE)], asking=True)
            if all("Test passed" in " ".join(answer) for answer in loaded):
                break
        found = {}
        for kind in ("cow", "zombie", "bat"):
            answer = " ".join(server.ask(f"execute in t:{name} if entity @e[type={kind},x={west - 16},y=-64,z={north - 16},dx={SIDE * 16 + 32},dy=384,dz={SIDE * 16 + 32}]"))
            found[kind] = int(re.search(r"count: (\d+)", answer + " count: 0").group(1))
        return found
    for at, rule in enumerate((True, False)):
        for name in ("with", "without"):
            context.case(f"{'the rule' if rule else 'no rule'} of spawning, {name} creatures", lambda: animals(name, rule, 40 + at * 40))
