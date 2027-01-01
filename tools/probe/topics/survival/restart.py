# SPDX-License-Identifier: AGPL-3.0-only
"""Two parallel sets of deadlines, one continuous and one reopened at cooking tick 100.
Check input consumption, output, progress and total together at 1, 199, 200, 201, 400.
A release on the stone deadline means a stale check reached oak. A later release
belongs to the second press. Compare the two plate types and the weighted pair.
A brain fan dead before tick 160 inherited a tube fan deadline. Compare wet, re-dried
and uninterrupted fans. Compare both catalysts' charge lists and bloom with spread
on the floor and at the build limit. One owner vs two distinguishes selection from
duplication. Seed 173, sixteen fans per treatment and eight catalyst pairs at each
height per run. The restart row measures any elapsed startup ticks. No samples are
imputed inside that gap. The course before a shutdown counts from item placement.
"""
from probekit import ProbeError
from topics.survival.scene import Scene, changes, value

FURNACE = 'furnace[container=[{slot:0,item:{id:"minecraft:beef",count:3}},{slot:1,item:{id:"minecraft:coal",count:1}}]]'
FANS = [(x, z) for z in (1, 3, 5) for x in range(-12, 20, 2)]
PAIRS = [(x, y, z) for y in (-60, 318) for x in (-16, 0, 16, 32) for z in (-13, 26)]
PLATES = (("stone_pressure_plate", "oak_pressure_plate"), ("oak_pressure_plate", "stone_pressure_plate"),
          ("light_weighted_pressure_plate", "heavy_weighted_pressure_plate"))


def run(context):
    server = context.server
    s = Scene(context)
    server.rules(mob_loot=True)

    def trial(restart):
        nonlocal s
        s.clear("tp bob 8.5 318 10.5", "?fill -13 -60 0 20 -60 6 glass", "?fill -13 -61 0 20 -61 6 stone")
        for x, y, z in PAIRS:
            s.setup(f"?fill {x - 6} {y - 1} {z - 6} {x + 6} {y - 1} {z + 6} stone",
                    f"?fill {x - 6} {y} {z - 6} {x + 6} {y + 1} {z + 6} air",
                    f"fill {x - 4} {y} {z - 1} {x + 4} {y + 1} {z - 1} stone",
                    *(f"setblock {x + dx} {y} {z} sculk_catalyst" for dx in (-2, 2)))
        s.hold(FURNACE)
        s.flush()
        s.alice.use_on(8, -61, 8, cursor=(.5, 1, .5))
        s.alice.request(op="settle")
        s.require("block 8 -60 8 furnace")
        begin = server.game_time()
        log = {"furnace": [], "releases": [], "fans": [], "charges": [], "packets": []}

        def press(index):
            button = ("stone_button", "oak_button")[index]
            s.setup(f"setblock 9 -60 9 {button}[face=floor]",
                    *(f"setblock {x} -60 10 {pair[index]}" for x, pair in enumerate(PLATES, 12)))
            s.alice.use_on(9, -60, 9, cursor=(.5, .1, .5))
            s.alice.request(op="settle")
            s.require(f"block 9 -60 9 {button}[powered=true]")
            s.setup(*(f"summon armor_stand {x}.5 -60 10.5 {{NoGravity:1b}}" for x in range(12, 15)))

        def observe(t, reopening=False):
            if t in (0, 1, 99, 100, 101, 199, 200, 201, 399, 400) or reopening:
                log["furnace"].append([t, s.data("block 8 -60 8")])
            if 90 <= t <= 135:
                device = int(t >= 95)
                button = ("stone_button", "oak_button")[device]
                checks = [f"9 -60 9 {button}[powered=true]"] + [
                    f"{x} -60 10 {pair[device]}" + ("[power=1]" if "weighted" in pair[device] else "[powered=true]")
                    for x, pair in enumerate(PLATES, 12)]
                changes(log["releases"], t, s.blocks(*checks))
            if 98 <= t <= 205:
                kind = "tube" if t < 100 else "brain"
                flags = s.blocks(*(f"{x} -60 {z} {kind}_coral_fan" for x, z in FANS))
                wet = s.blocks(*(f"{x} -60 {z} {kind}_coral_fan[waterlogged=true]" for x, z in FANS))
                changes(log["fans"], t, [kind, flags, wet])
            if 97 <= t <= 170:
                queries = [f"data get block {x + dx} {y} {z}" for x, y, z in PAIRS for dx in (-2, 2)]
                charges = [value(lines) for lines in server.answers(queries, asking=True)]
                bloom = s.blocks(*(f"{x + dx} {y} {z} sculk_catalyst[bloom=true]"
                                   for x, y, z in PAIRS for dx in (-2, 2)))
                changes(log["charges"], t, [charges, bloom])
                if t in (99, 100, 170) or reopening:
                    # Clients have to acquire the chunks again after a restart. Read the shared
                    # faces directly as well, including the wall's top row at the build limit.
                    faces = s.blocks(*(f"{x + dx} {y + dy} {z + dz} sculk" for x, y, z in PAIRS
                                       for dx in (-1, 0, 1) for dy, dz in ((-1, 0), (0, -1), (1, -1))))
                    log.setdefault("floor and wall", []).append([t, faces])
            if 89 <= t <= 205:
                changes(log["packets"], t, s.watch())

        observe(0)
        for t in (1, 50, *range(89, 206), 399, 400):
            elapsed = server.game_time() - begin
            if elapsed >= t:
                continue
            if elapsed < t - 1:
                s.step(t - elapsed - 1)
            if t == 90:
                press(0)
            if t in (94, 98):
                # A dropped stand could keep a wooden or weighted plate active.
                s.setup("tp @e[type=armor_stand] 26.5 -60 10.5")
            if t == 95:
                press(1)
            if t == 98:
                for x, y, z in PAIRS:
                    s.setup(f'summon cow {x + .5} {y} {z + .5} {{NoAI:1b,Tags:["victim"]}}',
                            f"damage @e[tag=victim,x={x},y={y},z={z},distance=..2,limit=1] 100 player_attack by alice")
            s.step()
            if t in (93, 97):
                for x, pair in enumerate(PLATES, 12):
                    kind = pair[int(t == 97)]
                    state = "power=1" if "weighted" in kind else "powered=true"
                    s.require(f"block {x} -60 10 {kind}[{state}]")
            if t == 50:
                s.setup(*(f"setblock {x} -60 {z} tube_coral_fan[waterlogged=false]" for x, z in FANS))
            if t == 100:
                s.setup(*(f"setblock {x} -60 {z} brain_coral_fan[waterlogged=false]" for x, z in FANS))
                s.setup(*(f"setblock {x} -60 {z} brain_coral_fan[waterlogged=true]" for x, z in FANS if z != 1))
            if t == 115:
                s.setup(*(f"setblock {x} -60 {z} brain_coral_fan[waterlogged=false]" for x, z in FANS if z == 5))
            observe(t)
            if t == 100 and restart:
                server.stop()
                if server.kind == "circuit":
                    server.operator = None
                server.start()
                server.freeze()
                server.load(*context.data["world"]["load"])
                s = Scene(context, settle=0)
                s.setup("tp bob 8.5 318 10.5")
                now = server.game_time() - begin
                if now < t or now >= 115:
                    raise ProbeError(f"clock resumed at {now}, missed a treatment")
                log["resumed"] = now
                observe(now, reopening=True)
        log["fan cells"] = FANS
        log["catalyst centres"] = PAIRS
        return log

    context.case("continuous", lambda: trial(False))
    context.case("reopened", lambda: trial(True))
