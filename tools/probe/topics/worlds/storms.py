# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 52. Two 4000-tick sprints per rod arrangement, difficulty and spawning rule.
The measured interval can include an extra sprint tick. Log each new bolt once in the pack,
with all candidate bodies, active rods and trap data. No natural traps is a lower bound on
rarity. Eight forced trap controls per setting measure activation and horseman equipment
separately. Compare natural strike coordinates, transformations and horses with spawning off
and with two equally tall rods. An empty interval says nothing about an individual target.
"""
from probekit import encounter


def prepare(context):
    encounter.prepare(context, "lightning_bolt creeper witch villager cow skeleton_horse skeleton",
                      checks={f"rod{x}": f"if block {x} -60 8 lightning_rod[powered=true]" for x in (0, 16)},
                      files={"function:watch/gate.mcfunction": (
                          "execute if data storage watch:log on run function watch:tick\n"
                          "execute if data storage watch:log storm if entity @e[type=lightning_bolt,tag=!seen] "
                          "run function watch:flash\n"),
                          "function:watch/flash.mcfunction": "function watch:sample\ntag @e[type=lightning_bolt] add seen\n"})


def run(context):
    watch = encounter.Watch(context)
    server = context.server
    server.rules(fire_tick=False)
    server.setup("time set noon", "weather thunder 100000", "tp alice 8.5 -60 8.5",
                 "effect give alice resistance infinite 4 true")
    server.step(220)

    def storm(rods):
        watch.clear("?setblock 0 -60 8 air", "?setblock 16 -60 8 air",
                    *(f'summon {kind} {x}.5 -60 {z}.5 {{NoAI:1b,PersistenceRequired:1b,Tags:["exposed"]}}'
                      for x in range(-12, 38, 8) for kind, z in (("villager", 1), ("creeper", 16), ("cow", 25))))
        if rods:
            server.setup("setblock 0 -60 8 lightning_rod", "setblock 16 -60 8 lightning_rod")
        server.setup("data modify storage watch:log frames set value []", "function watch:sample",
                     "data modify storage watch:log storm set value 1b")
        try:
            server.sprint(4000)
        finally:
            server.setup("data remove storage watch:log storm")
        server.setup("function watch:sample")
        frames = watch.frames()
        if len(frames) < 2 or frames[-1]["time"] - frames[0]["time"] < 4000:
            raise encounter.ProbeError("incomplete storm interval")
        return {"frames": frames}

    def trap():
        watch.clear("tp alice 8.5 -60 8.5")
        server.setup("summon skeleton_horse 8.5 -60 14.5 {SkeletonTrap:1b}")
        return watch.take(20)

    for difficulty in ("easy", "normal", "hard"):
        server.setup(f"?difficulty {difficulty}")
        for on in (False, True):
            server.rules(mob_spawning=on)
            for rods in (True, False):
                for n in range(2):
                    context.case(f"{difficulty} spawning {on} rods {rods} {n+1}", lambda: storm(rods))
            for n in range(8):
                context.case(f"{difficulty} spawning {on} trap {n+1}", trap)
