# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718. Eight repetitions per setup. The first pulse aims outside a range-one cage. Arm it
again while the first animal occupies that exact point, or remove the animal for the control.
A second spawn despite occupancy separates collision from the nearby limit. Compare delays on
failure. A negative age or baby flag at birth must agree with both viewers' first metadata, also
for a cart moving on rails. Check its recorded position at release.
"""
from probekit import field


def prepare(context):
    field.prepare(context, ("Pos", "Motion", "Age", "IsBaby", "Delay", "SpawnData"),
                  selectors=("@e[type=!player]", "alice"), kinds=("cow", "pig", "spawner_minecart", "player"),
                  events=True, extra=("execute if entity @s[type=player] run data modify storage field:tmp r.cage "
                                      "set from block 2 -60 0 Delay",))


def run(context):
    s = context.server
    viewers = (s.join("alice"), s.join("bob"))
    s.setup("tick rate 200", "time set noon", "tp alice 0.5 -60 3.5", "tp bob 9.5 -60 4.5",
            "fill -2 -61 -3 18 -61 6 grass_block", "fill 0 -60 -2 16 -60 -2 rail[shape=east_west]")
    s.step(10)

    def pulses(moving, young, free):
        s.setup("?setblock 2 -60 0 air")
        field.clear(s)
        data = ('SpawnData:{entity:{id:"minecraft:cow",NoAI:1b,Pos:[9.5d,-60.0d,0.5d]' +
                (',Age:-24000' if young else '') +
                '}},Delay:5s,MinSpawnDelay:200s,MaxSpawnDelay:200s,SpawnCount:1s,SpawnRange:1s,'
                'RequiredPlayerRange:16s,MaxNearbyEntities:1s')
        if moving:
            begin = f"summon spawner_minecart 2.5 -59.94 -1.5 {{Motion:[0.3d,0d,0d],{data}}}"
            rearm = "data merge entity @e[type=spawner_minecart,limit=1] {Delay:0s}"
        else:
            begin = f"setblock 2 -60 0 spawner{{{data}}}"
            rearm = "data merge block 2 -60 0 {Delay:0s}"
        reset = ("?tp @e[type=cow] 17.5 -60 0.5",) if free else ()
        return field.measure(context, 48, viewers=viewers, actions={1: (begin,), 16: (*reset, rearm)})

    for moving in (False, True):
        for young in (False, True):
            for free in (False, True):
                for i in range(8):
                    context.case(f"cart {moving} baby {young} cleared {free} run {i}", lambda: pulses(moving, young, free))
