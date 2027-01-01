# SPDX-License-Identifier: AGPL-3.0-only
"""What players are told when farmland dries or is trampled under them and when eggs crack.

Bob watches. "drying" has Alice, a cow and a stick on farmland that random ticks turn to
dirt. "trampling" is a fall that always tramples. "eggs" are falls until one of them cracks
an egg, with the packets of that turn alone. "sneaking" counts cracks in thirty falls and
then tramples farmland.
"""
from probekit.survival import Trial, move


def run(context):
    server = context.server
    trial = Trial(context, "alice", "bob", rate=100)
    alice = trial.players["alice"]
    server.setup("gamerule naturalRegeneration false")
    wanted = ("world_event", "block_change", "sound_effect", "position", "sync_entity_position", "rel_entity_move",
              "entity_teleport", "multi_block_change", "entity_velocity")

    def place(floor, above="air", at="0.5 -60 0.5"):
        server.setup("?kill @e[type=!player]", "?fill -3 -61 -3 3 -50 3 air", f"fill -3 -61 -3 3 -61 3 {floor}",
                     f"fill -1 -60 -1 1 -60 1 {above}", f"tp alice {at} 0 0", "tp bob 6.5 -60 6.5 90 0",
                     "effect give alice instant_health 1 9")
        server.step(25)

    def seen():
        server.step(2)
        events = trial.events(extra=("world_event", "multi_block_change", "sync_entity_position"))
        return {name: [e for e in rows if e[0] in wanted] for name, rows in events.items()}

    def drying():
        place("farmland", at="0.5 -60.0625 0.5")
        alice.batch(move(.5, -60.0625, .5, True))
        server.setup('summon cow 2.5 -60.0625 0.5 {NoAI:1b}', 'summon item -1.5 -60.0625 0.5 {Item:{id:"minecraft:stick",count:1}}',
                     "gamerule doMobSpawning false")
        server.step(5)
        trial.events()
        server.setup("gamerule randomTickSpeed 4000")
        server.step(2)
        server.setup("gamerule randomTickSpeed 0")
        return [seen(), trial.data("alice", ("Pos",)), trial.entities("cow", ("Pos",)), trial.entities("item", ("Pos",))]

    def fall(floor, above, surface, height):
        place(floor, above, f"0.5 {surface + height} 0.5")
        y = surface + height
        alice.batch(move(.5, y, .5))
        while y > surface + .9:
            y -= .9
            alice.batch(move(.5, y, .5))
        server.step(1)
        trial.events()
        alice.batch(move(.5, surface, .5, True))
        return seen()

    def trampling(mode):
        server.setup(f"gamemode {mode} alice")
        try:
            return [fall("farmland", "air", -60.0625, 2.7), trial.data("alice", ("Pos", "foodExhaustionLevel"))]
        finally:
            server.setup("gamemode survival alice")

    def eggs(count):
        for attempt in range(40):
            found = fall("sand", f"turtle_egg[eggs={count}]", -59.5625, 2.7)
            if any(e[0] == "sound_effect" and "egg" in str(e[1]["sound"]) for e in found["alice"]):
                return found
        return ["no egg cracked", found]

    def sneaking():
        alice.sneak(True)
        cracks = 0
        for _ in range(30):
            found = fall("sand", "turtle_egg[eggs=4]", -59.5625, 2.7)
            cracks += sum(e[0] == "sound_effect" and "egg" in str(e[1]["sound"]) for e in found["alice"])
        trampled = trampling("survival")
        alice.sneak(False)
        return [cracks, trampled]

    context.case("drying", drying)
    for mode in ("survival", "creative", "adventure"):
        context.case(f"trampling in {mode}", lambda: trampling(mode))
    for count in (1, 3):
        context.case(f"eggs, {count}", lambda: eggs(count))
    context.case("sneaking", sneaking)
