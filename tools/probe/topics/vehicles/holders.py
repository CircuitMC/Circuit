# SPDX-License-Identifier: AGPL-3.0-only
"""Bodies that hold items, summoned with short names, without a count, without a slot, with an item that does not exist
and with a slot beyond the last. Kept is what they hold one tick later.
"""
from probekit.film import Film

BODIES = {
    "hopper_minecart": ("Items", ""), "chest_minecart": ("Items", ""), "oak_chest_boat": ("Items", ""), "bamboo_chest_raft": ("Items", ""),
    "donkey": ("Items", "ChestedHorse:1b,NoAI:1b,"), "llama": ("Items", "ChestedHorse:1b,Strength:3,NoAI:1b,"),
    "villager": ("Inventory", "NoAI:1b,"), "allay": ("Inventory", "NoAI:1b,"), "pillager": ("Inventory", "NoAI:1b,"),
    "piglin": ("Inventory", "NoAI:1b,IsImmuneToZombification:1b,"),
}
ITEMS = {
    "short name": "{@1id:stone,count:3}", "no count": '{@1id:"minecraft:stone"}', "byte count": '{@1id:"minecraft:stone",count:3b}',
    "unknown item": '{@1id:"minecraft:nothing",count:1},{@2id:"minecraft:dirt",count:2}', "no id": '{@1count:3},{@2id:"minecraft:dirt"}',
    "no slot": '{id:"minecraft:stone",count:3}', "two in a slot": '{@1id:"minecraft:stone",count:3},{@1id:"minecraft:dirt",count:2}',
    "slot beyond": '{@99id:"minecraft:stone",count:3},{@2id:"minecraft:dirt",count:2}',
}


def prepare(context):
    context.film = Film(context.server, "@e[tag=holder]")


def run(context):
    s = context.server
    s.setup("tick rate 100")

    def held(kind, key, more, items):
        for number in (1, 2, 99):
            items = items.replace(f"@{number}", f"Slot:{number}b," if key == "Items" else "")
        s.setup("?kill @e[type=!player]")
        s.step(21)
        s.setup("?kill @e[type=!player]")
        s.step(2)
        rows = context.film.record(1, lambda rows: [row.get(key) for row in rows],
                                   [f"summon {kind} 2.5 -60 8.5 {{Tags:[holder],{more}{key}:[{items}]}}"])
        return rows[0][1]

    for kind, (key, more) in BODIES.items():
        context.case(kind, lambda: {name: held(kind, key, more, items) for name, items in ITEMS.items() if key == "Items" or "lot" not in name})
