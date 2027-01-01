# SPDX-License-Identifier: AGPL-3.0-only
"""Separate loss of the source from loss of support power and the lamp's off delay.
Use the wire as a neighbouring power reader. Client updates can coalesce inside a tick.
Compare the eighth shutoff with the first seven, through relight. Compare rail shape
under direct power with the same junction beside a sensor or a playing record.
On contact compare selected vibration, travel, last frequency, power and comparator.
A click at input 10 but not 1 distinguishes contact from a walk event. A forced phase
change may cancel the pending signal or just its visible effect. World seed 173,
one trial per fixed timing. Incidental sound pitch and particles can vary.
"""
from topics.survival.scene import Scene, changes, move


def run(context):
    s = Scene(context)

    def follow(ticks, read, act=lambda tick: None):
        log = []
        s.flush()
        for tick in range(ticks + 1):
            act(tick)
            if tick:
                s.step()
            changes(log, tick, [read(), s.watch()])
        return log

    def crush(plate):
        device = "stone_pressure_plate" if plate else "stone_button"
        lamp = "8 -61 7" if plate else "8 -60 6"
        wire = "8 -61 9" if plate else "9 -60 7"
        mount = [] if plate else ["setblock 8 -60 7 stone"]
        s.clear("setblock 6 -60 8 piston[facing=east]", "setblock 7 -60 8 stone", *mount,
                f"setblock {lamp} redstone_lamp", f"setblock {wire} redstone_wire",
                f"setblock 8 -60 8 {device}" + ("" if plate else "[face=wall,facing=south]"))
        if plate:
            s.setup("summon armor_stand 8.5 -60 8.5 {NoGravity:1b}")
        else:
            s.alice.use_on(8, -60, 8, face=3, cursor=(.5, .5, .1))
            s.alice.request(op="settle")
        s.step(2)
        s.require(f"block 8 -60 8 {device}[powered=true]")
        s.require(f"block {lamp} redstone_lamp[lit=true]")

        def see():
            return [s.blocks(f"8 -60 8 {device}[powered=true]", f"{wire} redstone_wire[power=15]",
                             f"{lamp} redstone_lamp[lit=true]", "6 -60 8 piston[extended=true]"), s.items()]
        return follow(9, see, lambda tick: s.setup("setblock 5 -60 8 redstone_block") if tick == 1 else None)
    context.case("wall button destroyed", lambda: crush(False))
    context.case("occupied plate destroyed", lambda: crush(True))

    def burn():
        s.clear("setblock 8 -60 8 stone", "setblock 8 -59 8 redstone_torch", "setblock 9 -59 8 redstone_lamp")

        def switch(tick):
            if tick in range(1, 48, 3):
                source = "lever[face=wall,facing=west,powered=true]" if tick % 6 == 1 else "air"
                s.setup(f"setblock 7 -60 8 {source}")
                if tick == 1:
                    s.require("block 7 -60 8 lever[powered=true]")
        s.require("block 8 -59 8 redstone_torch[lit=true]")
        return follow(215, lambda: s.blocks("8 -59 8 redstone_torch[lit=true]", "9 -59 8 redstone_lamp[lit=true]"), switch)
    context.case("eight shutoffs and relight", burn)

    def junction(source, force):
        s.clear("setblock 7 -60 8 rail[shape=east_west]", "setblock 9 -60 8 rail[shape=east_west]",
                "setblock 8 -60 9 rail", "setblock 8 -60 8 rail", f"setblock 8 -60 7 {source}",
                "setblock 8 -60 4 lever[face=floor]", "tp alice 8.5 -60 5.5 0 20")
        s.step(60)
        if source == "jukebox":
            s.hold("music_disc_cat")

        def act(tick):
            if source == "stone" and tick in (1, 15):
                s.setup(f"setblock 8 -60 7 {'redstone_block' if tick == 1 else 'stone'}")
            if source == "jukebox" and tick in (1, 15):
                s.alice.use_on(8, -60, 7, face=2, cursor=(.5, .5, 0))
                s.alice.request(op="settle")
            if source == "sculk_sensor" and tick == 1:
                s.alice.use_on(8, -60, 4)
                s.alice.request(op="settle")
            if force and tick == 2:
                s.setup("setblock 8 -60 7 sculk_sensor[sculk_sensor_phase=cooldown]")

        def see():
            rails = s.blocks(*(f"8 -60 8 rail[shape={shape}]" for shape in ("south_east", "south_west", "east_west")))
            return [rails, s.data("block 8 -60 7") if source != "stone" else None]
        return follow(55, see, act)
    for source in ("stone", "jukebox", "sculk_sensor"):
        context.case(f"rail beside {source}", lambda: junction(source, False))
    context.case("phase changed during travel", lambda: junction("sculk_sensor", True))

    def step_on(power):
        end = 9 + 16 - power
        s.clear("?fill 9 -60 8 24 -60 8 air", "setblock 8 -60 9 stone_slab",
                "setblock 8 -60 8 calibrated_sculk_sensor[facing=west]", "setblock 7 -60 8 comparator[facing=east]",
                f"fill 9 -60 8 {end - 1} -60 8 redstone_wire", f"setblock {end} -60 8 redstone_block",
                "tp alice 8.5 -59.5 9.5 180 30")
        s.step(60)
        s.require(f"block 9 -60 8 redstone_wire[power={power}]")

        def act(tick):
            if 1 <= tick <= 5:
                move(s.alice, 8.5, -59.5, 9.5 - tick * .2)
                s.alice.request(op="settle")

        def see():
            outputs = s.blocks(*(f"8 -60 8 calibrated_sculk_sensor[power={n}]" for n in range(16)))
            return {"position": s.data("entity alice Pos"), "sensor": s.data("block 8 -60 8"),
                    "power": outputs.index(True) if any(outputs) else None,
                    "comparator": s.data("block 7 -60 8")}
        return follow(45, see, act)
    for power in (10, 1):
        context.case(f"contact rear {power}", lambda: step_on(power))
