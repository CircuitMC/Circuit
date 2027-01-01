# SPDX-License-Identifier: AGPL-3.0-only
"""Censuses log each new arrival once. A frozen census before the first turn isolates generation."""
from . import ProbeError, field

FISH = ("cod", "salmon", "pufferfish", "tropical_fish", "squid", "dolphin", "glow_squid", "axolotl")
HERDS = ("cow", "sheep", "pig", "chicken", "horse", "donkey", "rabbit", "wolf", "llama", "fox", "bee", "cat")
NETHER = ("strider", "ghast", "blaze", "magma_cube", "skeleton", "wither_skeleton", "hoglin", "piglin",
          "piglin_brute", "zombified_piglin", "zoglin", "enderman")


def prepare(context, kinds, *, biomes=(), floors=(), light=False, files=None, extra=(), selector=None):
    files = dict(files or {})
    samples = []
    for what, choices, where in (("biome", biomes, "~ ~ ~"), ("block", floors, "~ ~-1 ~")):
        for name in choices:
            samples.append(f'execute if {what} {where} minecraft:{name} run data modify storage field:tmp r.{what} set value "{name}"')
    if light:
        for n in range(16):
            files[f"predicate:field/l{n}.json"] = {"condition": "minecraft:location_check", "predicate": {"light": {"light": n}}}
            samples.append(f"execute if predicate field:l{n} run data modify storage field:tmp r.light set value {n}")
    kinds = (*kinds, "bat", "item", "experience_orb")
    field.prepare(context, ("Pos", "Age", "IsBaby", "Size", "PersistenceRequired", "FromBucket", "variant"),
                  selectors=(), kinds=kinds, files=files, extra=(*samples, *extra, "tag @s add counted"),
                  before=(f"execute at alice as {selector or '@e[type=!player,tag=!counted,distance=..128]'} "
                          "at @s run function field:sample",))


def load(server, dimension, x, z, width, depth):
    """Wait for every requested column. x, z are the block coordinates of the north-west corner."""
    prefix = f"execute in {dimension} "
    server.setup(f"{prefix}run forceload add {x} {z} {x + width * 16 - 1} {z + depth * 16 - 1}")
    checks = [f"{prefix}if loaded {x + i * 16} 64 {z + j * 16}" for i in range(width) for j in range(depth)]
    for _ in range(100):
        if all("Test passed" in answer for answer in server.answers(checks, asking=True)):
            return
        server.step(5)
    raise ProbeError(f"unloaded census area in {dimension}")


def noise(top, block, sea, nether=False):
    """The constant-density test terrain of worlds/first_animals with an adjustable water line."""
    zero = ("barrier", "fluid_level_floodedness", "fluid_level_spread", "lava", "temperature", "vegetation",
            "continents", "erosion", "depth", "ridges", "initial_density_without_jaggedness", "vein_toggle",
            "vein_ridged", "vein_gap")
    density = {"type": "minecraft:y_clamped_gradient", "from_y": top - 32, "to_y": top + 32, "from_value": 1, "to_value": -1}
    return {"disable_mob_generation": nether, "aquifers_enabled": False, "ore_veins_enabled": False,
            "legacy_random_source": False, "sea_level": sea,
            "noise": {"height": 128 if nether else 384, "min_y": 0 if nether else -64,
                      "size_horizontal": 1, "size_vertical": 2},
            "default_block": {"Name": f"minecraft:{block}"}, "default_fluid": {"Name": "minecraft:water"},
            "noise_router": {**dict.fromkeys(zero, 0), "final_density": -1 if nether else density},
            "surface_rule": {"type": "minecraft:sequence", "sequence": []}, "spawn_target": []}


def census(context, ticks, **options):
    s = context.server
    s.rules(mob_spawning=True)
    try:
        return field.measure(context, ticks, **options)
    finally:
        s.rules(mob_spawning=False)
