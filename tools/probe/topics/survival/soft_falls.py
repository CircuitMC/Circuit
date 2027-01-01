# SPDX-License-Identifier: AGPL-3.0-only
"""Falls at one move per turn, the pace of a real client, unlike survival/landings.

Each row is [height, damage, damage types, sounds]. "tramples" and "eggs" are random: a row
counts the trials that left the block changed. Compare the shares, and the heights at which
they are zero or whole.
"""
from probekit.survival import Trial, move, respawn

SOFT = {"hay_block": 0, "honey_block": -.0625, "red_bed[part=foot]": -.4375, "slime_block": 0, "powder_snow": 0,
        "pointed_dripstone[vertical_direction=up]": -.3125, "pointed_dripstone[vertical_direction=up,thickness=base]": 0,
        "stone": 0}
THROUGH = ("water", "cobweb", "sweet_berry_bush[age=0]", "sweet_berry_bush[age=3]", "powder_snow", "ladder[facing=north]",
           "vine[south=true]", "scaffolding", "twisting_vines", "bubble_column", "lava", "fire",
           "ladder[facing=south]", "oak_trapdoor[facing=north,open=true]", "air")


def run(context):
    server = context.server
    trial = Trial(context, "alice", rate=100)
    alice = trial.players["alice"]
    server.setup("gamerule naturalRegeneration false", "gamerule doFireTick false")

    def place(block):
        server.setup("?kill @e[type=!player]", "?fill -2 -60 -2 2 -30 2 air", "?fill -2 -61 -2 2 -61 2 stone", "?kill @e[type=item]")
        if block.startswith("red_bed"):
            server.setup("setblock 0 -60 0 red_bed[facing=south,part=foot]", "setblock 0 -60 1 red_bed[facing=south,part=head]")
        elif block.startswith(("ladder", "vine")):
            server.setup("setblock 0 -60 1 stone", "setblock 0 -60 -1 stone", f"setblock 0 -60 0 {block}")
        elif block.startswith("sweet"):
            server.setup("setblock 0 -61 0 dirt", f"setblock 0 -60 0 {block}")
        elif block != "air":
            server.setup(f"setblock 0 -60 0 {block}")

    def fall(block, height, surface, sneak=False, pace=True, effect=None):
        place(block)
        top = surface + height
        server.setup("?clear alice", "?effect clear alice", "effect give alice instant_health 1 9", f"tp alice 0.5 {top} 0.5 0 0")
        server.step(25)
        server.setup("?effect clear alice", *([effect] if effect else []))
        alice.sneak(sneak)
        alice.batch(move(.5, top, .5))
        server.step(2)
        trial.events()
        before = trial.data("alice", ("Health",))["Health"]
        y = top
        while y > surface:
            y = surface if y - surface < .95 else y - .9
            alice.batch(move(.5, y, .5, y == surface))
            if pace:
                server.step(1)
        server.step(1)
        events = trial.events("alice")["alice"]
        row = [height, round(before - trial.data("alice", ("Health",))["Health"], 3),
               [e[1]["sourceTypeId"] for e in events if e[0] == "damage_event"],
               [e[1]["sound"] for e in events if e[0] in ("sound_effect", "entity_sound_effect")]]
        alice.sneak(False)
        if row[1] >= before:
            respawn(alice)
            server.step(2)
        return row

    for block, depth in SOFT.items():
        for sneak in (False, True):
            heights = (1.2, 1.7, 2.2, 2.7, 3.3, 3.8, 4.3, 5.1, 6.4) if "dripstone" in block else (4.5, 9.3, 13.7, 20.6)
            context.case(f"on {block}{' sneaking' if sneak else ''}", lambda: [fall(block, h, -59 + depth, sneak) for h in heights])
    for block in THROUGH:
        context.case(f"through {block}", lambda: [fall(block, h, -60) for h in (4.5, 9.3)])
    context.case("effects", lambda: [[e, *fall("stone", 9.3, -59, effect=f"effect give alice {e}")] for e in
                                     ("slow_falling 60", "jump_boost 60 0", "jump_boost 60 4", "levitation 60", "resistance 60 0")])

    def broken(floor, height, trials, soil, keep="true", mode="survival"):
        count = 0
        server.setup(f"gamerule mobGriefing {keep}", f"gamemode {mode} alice")
        surface = -60 + soil
        for _ in range(trials):
            server.setup("?fill -2 -61 -2 2 -60 2 air", "fill -2 -61 -2 2 -61 2 sand", "?effect clear alice",
                         "effect give alice instant_health 1 9", f"?setblock 0 {-61 if soil < 0 else -60} 0 {floor}",
                         f"tp alice 0.5 {surface + height} 0.5 0 0")
            server.step(1)
            alice.batch(move(.5, surface + height, .5))
            y = surface + height
            while y > surface:
                y = surface if y - surface < .95 else y - .9
                alice.batch(move(.5, y, .5, y == surface))
            server.step(1)
            same = server.ask(f"execute if block 0 {-61 if soil < 0 else -60} 0 {floor}")
            count += "Test passed" not in " ".join(same)
        server.setup("gamerule mobGriefing true", "gamemode survival alice")
        return [height, count, trials]

    for keep in ("true", "false"):
        context.case(f"tramples farmland, mobGriefing {keep}",
                     lambda: [broken("farmland[moisture=7]", h, 40, -.0625, keep) for h in (.4, .7, .9, 1.1, 1.25, 1.6, 3)])
    context.case("tramples farmland in creative", lambda: [broken("farmland[moisture=7]", h, 20, -.0625, mode="creative") for h in (1.1, 3)])
    context.case("eggs under a fall", lambda: [broken("turtle_egg[eggs=3]", h, 60, .4375) for h in (.3, 1.2, 3)])

    def still(walk, sneak):
        broken_after = []
        for _ in range(4):
            server.setup("?fill -2 -61 -2 2 -60 2 air", "fill -2 -61 -2 2 -61 2 sand", "fill -1 -60 -1 1 -60 1 turtle_egg[eggs=4]",
                         "tp alice 0.5 -59.5625 0.5 0 0")
            server.step(1)
            alice.sneak(sneak)
            for turn in range(100):
                shift = (turn % 2) * .2 if walk else 0
                alice.batch(move(.5 + shift, -59.5625, .5, True))
                server.step(1)
            left = sum(n * ("Test passed" in " ".join(server.ask(f"execute if block 0 -60 0 turtle_egg[eggs={n}]"))) for n in range(1, 5))
            broken_after.append(left)
        alice.sneak(False)
        return broken_after

    for walk in (False, True):
        for sneak in (False, True):
            context.case(f"eggs under {'steps' if walk else 'a still player'}{' sneaking' if sneak else ''}", lambda: still(walk, sneak))
