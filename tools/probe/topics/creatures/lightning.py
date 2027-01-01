# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 41, sixteen independent strikes per target, normal difficulty and fire spread off.

The first frame with a witch dates replacement, even when the tag disappears. Compare UUID,
passengers and position to distinguish conversion, dismount and death. A second color change
within one bolt means the mooshroom guard must follow flashes. Compare Fire, Health and the
two damage streams to separate player ignition from burning ground and repeated damage.
"""
from probekit import encounter


def prepare(context):
    encounter.prepare(context, "lightning_bolt villager witch mooshroom oak_boat",
                      checks={"fire": "if block 8 -60 8 fire"})


def run(context):
    watch = encounter.Watch(context)
    server = context.server
    server.rules(fire_tick=False)
    server.setup("gamemode spectator bob", "tp bob 8.5 -58 12.5", "tp alice 8.5 -60 8.5",
                 "attribute alice max_health base set 200", "time set midnight")
    server.step(65)

    def strike():
        watch.clear("effect give alice instant_health 1 9", "tp alice 8.5 -60 8.5",
                    'summon villager 20.5 -60 8.5 {Tags:["alone"],NoAI:1b}',
                    'summon oak_boat 32.5 -60 8.5 {Tags:["seat"]}',
                    'summon villager 32.5 -60 8.5 {Tags:["rider"],NoAI:1b}',
                    "ride @e[tag=rider,limit=1] mount @e[tag=seat,limit=1]",
                    *(f'summon mooshroom {x}.5 -60 20.5 {{Tags:["{color}"],Type:"{color}",NoAI:1b}}'
                      for x, color in ((8, "red"), (20, "brown"))))
        server.setup(*(f"summon lightning_bolt {x}.5 -60 {z}.5"
                       for x, z in ((8, 8), (20, 8), (32, 8), (8, 20), (20, 20))))
        result = watch.take(48)
        server.setup("?setblock 8 -60 8 water")
        server.step(2)
        server.setup("?fill 3 -60 3 13 -60 13 air replace water")
        return result

    for n in range(16):
        context.case(f"strike {n + 1}", strike)
