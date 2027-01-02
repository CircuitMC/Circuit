# SPDX-License-Identifier: AGPL-3.0-only
"""One creature per platform of three by three blocks, all dropped at once from one height.

A row is the health after the fall and, per platform, how many of the nine blocks are left.
Stone gives the plain damage of the kind. Farmland and eggs break by chance, so compare
which kinds can break them at all.
"""
from probekit.survival import Trial

KINDS = ("cow", "zombie", "goat", "villager", "horse", "creeper", "endermite", "fox", "llama", "zombie_horse", "slime", "chicken")
GROUND = {"stone": 0, "hay_block": 0, "slime_block": 0, "honey_block": -.0625, "powder_snow": 0, "cobweb": 0,
          "red_bed[part=foot]": -.4375, "pointed_dripstone[vertical_direction=up]": 0, "water": 0, "lava": 0,
          "sweet_berry_bush[age=3]": 0, "scaffolding": 0, "soul_sand": -.125}


def run(context):
    server = context.server
    trial = Trial(context, "alice", rate=200)
    server.setup("tp alice 8 -40 24", "gamemode spectator alice", "gamerule doMobLoot false", "gamerule fallDamage true")
    spots = {kind: (-12 + 8 * (i % 4), -12 + 8 * (i // 4)) for i, kind in enumerate(KINDS)}

    def drop(block, height, turns=60, state=""):
        server.setup("?kill @e[type=!player]", "?fill -16 -60 -16 16 -40 16 air", "fill -16 -61 -16 16 -61 16 stone")
        for x, z in spots.values():
            server.setup(f"fill {x - 1} -60 {z - 1} {x + 1} -60 {z + 1} {block}")
        server.step(2)
        for kind, (x, z) in spots.items():
            extra = ",Size:3" if kind == "slime" else ""
            server.setup(f"summon {kind} {x + .5} {-59 + height} {z + .5} {{Silent:1b,PersistenceRequired:1b,Motion:[0.0,0.0,0.0]{extra}}}")
        server.step(turns)
        name = block.partition("[")[0]
        rows = {}
        for kind, (x, z) in spots.items():
            found = trial.entities(kind, ("Health", "Pos"))
            left = sum("Test passed" in "".join(server.ask(f"execute if block {x + a} -60 {z + b} {name}"))
                       for a in (-1, 0, 1) for b in (-1, 0, 1))
            rows[kind] = [[[round(e["Health"], 4), round(e["Pos"][1], 4)] for e in found], left]
        return rows

    for block, surface in GROUND.items():
        context.case(block, lambda: [drop(block, height + surface) for height in (5.5, 12)])
    for rule in (True, False):
        server.setup(f"gamerule mobGriefing {str(rule).lower()}")
        for block, surface in {"farmland": -.0625, "turtle_egg[eggs=1]": -.5625}.items():
            context.case(f"{block}, mobGriefing {rule}", lambda: [drop(block, 6 + surface, 25) for _ in range(3)])
