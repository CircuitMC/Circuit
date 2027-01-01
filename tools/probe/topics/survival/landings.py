# SPDX-License-Identifier: AGPL-3.0-only
"""One fall per block and height. Steps of 0.9 blocks end exactly on the surface named with the block.

A row gives the health after the fall, whether the block stays and the damage types and
sounds the player received. Equal health on stone and on another block means the block
does not soften. Compare heights to tell a factor from a fixed reduction. The animals fall
by themselves. Their rows have no types. "through" cases pass a cell of the block on the
way to stone.
"""
from probekit.survival import Trial, enchant, move, respawn

GROUND = {"stone": 0, "hay_block": 0, "hay_block[axis=x]": 0, "slime_block": 0, "honey_block": -.0625,
          "red_bed[part=foot]": -.4375, "red_bed[part=head]": -.4375, "farmland": -.0625, "soul_sand": -.125, "mud": -.125,
          "magma_block": 0, "oak_leaves": 0, "sponge": 0, "white_wool": 0, "white_carpet": -.9375, "snow[layers=3]": -.75,
          "powder_snow": 0, "pointed_dripstone[vertical_direction=up]": -.3125, "turtle_egg[eggs=1]": -.5625,
          "scaffolding": 0, "stone_slab": -.5, "moss_block": 0, "glass": 0, "campfire[lit=false]": -.5625, "chest": -.125}
THROUGH = ("water", "cobweb", "sweet_berry_bush[age=1]", "powder_snow", "ladder[facing=north]", "vine[south=true]",
           "scaffolding", "twisting_vines", "lava", "oak_trapdoor[open=true]", "air")
ANIMALS = ("cow", "zombie", "horse", "goat", "fox", "chicken", "cat", "villager", "rabbit")


def run(context):
    server = context.server
    trial = Trial(context, "alice", rate=100)
    alice = trial.players["alice"]
    server.setup("gamerule naturalRegeneration false", "gamerule doMobLoot false")

    def place(block):
        server.setup("?kill @e[type=!player]", "?fill -1 -60 -1 1 -30 1 air", "?fill -1 -61 -1 1 -61 1 stone",
                     "?kill @e[type=item]")
        if block.startswith("red_bed"):
            part, other, far = ("foot", "head", 1) if "foot" in block else ("head", "foot", -1)
            server.setup(f"setblock 0 -60 0 red_bed[facing=south,part={part}]",
                         f"setblock 0 -60 {far} red_bed[facing=south,part={other}]")
        elif block.startswith(("ladder", "vine")):
            server.setup("setblock 0 -60 1 stone", f"setblock 0 -60 0 {block}")
        elif block.startswith("sweet_berry_bush"):
            server.setup("setblock 0 -61 0 dirt", f"setblock 0 -60 0 {block}")
        elif block != "air":
            server.setup(f"setblock 0 -60 0 {block}")

    def fall(block, height, setup=(), sneak=False, through=False):
        place(block)
        surface = -60 if through else -59 + GROUND[block]
        top = surface + height
        server.setup("?clear alice", "?effect clear alice", "effect give alice instant_health 1 9",
                     f"tp alice 0.5 {top} 0.5 0 0")
        server.step(25)
        server.setup("?effect clear alice", *setup)
        server.step(2)
        alice.batch(move(.5, top, .5))
        if sneak:
            alice.sneak(True)
        trial.events()
        y = top
        while y > surface:
            y = max(surface, y - .9)
            alice.batch(move(.5, y, .5, y == surface))
        server.step(1)
        health = trial.data("alice", ("Health",))["Health"]
        events = trial.events("alice")["alice"]
        if sneak:
            alice.sneak(False)
        stays = "Test passed" in " ".join(server.ask(f"execute if block 0 -60 0 {block.partition('[')[0]}"))
        if health <= 0:
            respawn(alice)
        server.step(1)
        return {"height": height, "health": health, "stays": stays,
                "types": [e[1]["sourceTypeId"] for e in events if e[0] == "damage_event"],
                "corrected": [e[1] for e in events if e[0] == "position"],
                "sounds": [e[1]["sound"] for e in events if e[0] in ("sound_effect", "entity_sound_effect")]}

    for block in GROUND:
        context.case(f"on {block}", lambda: [fall(block, height) for height in (2.7, 4.5, 11, 18)])
    for block in ("slime_block", "hay_block", "stone", "red_bed[part=foot]"):
        context.case(f"sneaking on {block}", lambda: [fall(block, height, sneak=True) for height in (4.5, 11)])
    for block in THROUGH:
        context.case(f"through {block}", lambda: [fall(block, height, through=True) for height in (4.5, 11)])
    boots = f"item replace entity alice armor.feet with iron_boots[{enchant(context.version, 'feather_falling', 4)}]"
    for name, setup in {"feather falling 4": (boots,), "jump boost 2": ("effect give alice jump_boost 60 1",),
                        "slow falling": ("effect give alice slow_falling 60",),
                        "resistance 2": ("effect give alice resistance 60 1",)}.items():
        context.case(f"with {name}", lambda: [fall(block, 11, setup) for block in ("stone", "hay_block", "red_bed[part=foot]")])

    def animals(block):
        place(block)
        server.setup(*(f"summon {kind} 0.5 {-45 + GROUND.get(block, 0)} 0.5 {{PersistenceRequired:1b,Silent:1b}}" for kind in ANIMALS))
        server.step(70)
        return {kind: [round(e["Health"], 4) for e in trial.entities(kind, ("Health",))] for kind in ANIMALS}

    server.setup("tp alice 12.5 -60 12.5", "gamerule maxEntityCramming 0")
    server.step(3)
    for block in ("stone", "hay_block", "slime_block", "honey_block", "red_bed[part=foot]", "powder_snow", "cobweb",
                  "pointed_dripstone[vertical_direction=up]"):
        context.case(f"animals on {block}", lambda: animals(block))
