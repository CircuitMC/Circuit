# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718, salts 0 through 127 with loot on and off. One scute timer at one, separately eight
weak baby pandas for 500 turns per salt. Count actual sneezes from sound and animation, including
windows with several or none. A reset timer without a scute separates renewal from item creation.
Compare launched stacks and saved named streams even on empty windows. Only launch velocities,
not the level random's private cursor, are observable for unnamed draws.
"""
from probekit import field


def prepare(context):
    field.prepare(context, ("Pos", "Motion", "Item", "scute_time", "Age", "MainGene", "HiddenGene"),
                  selectors=("@e[type=armadillo]", "@e[type=item,tag=!seen]", "@e[type=panda,tag=!seen]"),
                  after=("tag @e[type=!player,tag=!seen] add seen",), events=True)


def run(context):
    s = context.server
    bob = s.join("bob")
    s.setup("tick rate 1000", "gamemode spectator bob", "tp bob 0.5 -57 0.5")

    def trial(kind, salt):
        field.clear(s)
        if kind == "armadillo":
            s.setup('summon armadillo 1 -60 1 {Tags:["subject"],scute_time:1}')
        else:
            s.setup(*(f'summon panda {i % 4 * 3 - 4} -60 {i // 4 * 4 - 2} '
                      '{Tags:["subject"],Age:-24000,MainGene:"weak",HiddenGene:"weak",'
                      'attributes:[{id:"minecraft:movement_speed",base:0}]}' for i in range(8)))
        s.setup(f"random reset * {salt} false false")
        log = field.measure(context, 4 if kind == "armadillo" else 500, viewers=(bob,), subject=True)
        return {**log, "sequences": field.sequences(context)}

    for loot in (True, False):
        s.rules(mob_loot=loot)
        for kind in ("armadillo", "panda"):
            for salt in range(128):
                context.case(f"{kind}, loot {loot}, salt {salt}", lambda: trial(kind, salt))
