# SPDX-License-Identifier: AGPL-3.0-only
"""Commands look into sealed containers: each question is asked of a fresh one, which is read before and after.
A container without its table afterwards was opened by the question. Two containers without a seed follow the
state of the table's sequence, so the second one tells whether the question used up a draw.
"""
from probekit.scene import data

TABLE = "minecraft:chests/igloo_chest"
ASKED = {
    "if items": "execute if items block {} container.* *",
    "unless items": "execute unless items block {} container.* *",
    "if items, no match": "execute if items block {} container.0 minecraft:barrier",
    "copied from": "item replace entity @e[type=armor_stand,limit=1] weapon.mainhand from block {} container.0",
    "if data": "execute if data block {} Items",
    "replaced with air": "item replace block {} container.0 with air",
}


def run(context):
    server = context.server
    server.setup("summon armor_stand 0.5 -60 6.5 {NoGravity:1b,Invulnerable:1b}")

    def ask(block, question, seed):
        places = ("4 -60 4", "6 -60 4")
        server.setup(f"random reset {TABLE} 11 false false")
        for place in places:
            server.setup(f"?setblock {place} air", f'setblock {place} {block}{{LootTable:"{TABLE}"{seed}}}')
        rows = []
        for place in places:
            answer = server.ask(ASKED[question].format(place))
            rows.append([answer, data(server.ask(f"data get block {place}"), optional=True)])
        return rows

    for block in ("chest", "barrel", "dispenser", "decorated_pot"):
        for question in ASKED:
            for seed in ("", ",LootTableSeed:5L"):
                context.case(f"{block}: {question}{' with a seed' if seed else ''}", lambda: ask(block, question, seed))
