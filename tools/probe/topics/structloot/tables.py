# SPDX-License-Identifier: AGPL-3.0-only
"""A chest with a loot table and a seed of its own is opened by a player without Luck. The seed fixes
the stacks, their components and the slots, so equal servers agree exactly. Every built-in table but
those of blocks and creatures is tried, also those that no container names in the game. The flat world
has no structures, which leaves treasure maps without a target.
"""
from probekit.containers import contents

SEEDS = (1, 2, 3, -4, 5, 600, 7000000001)
ELSEWHERE = ("blocks/", "entities/")


def run(context):
    server = context.server
    client = server.join("alice")
    server.setup("tick rate 100", "gamemode survival alice", "tp alice 0.5 -60 0.5 0 30")
    server.step(2)

    def opened(table):
        found = {}
        for seed in SEEDS:
            server.setup("?setblock 0 -60 2 air", f'setblock 0 -60 2 chest[facing=north]{{LootTable:"minecraft:{table}",LootTableSeed:{seed}L}}')
            client.use_on(0, -60, 2, face=2, cursor=(.5, .5, 0))
            number = [p["windowId"] for way, name, p in client.rows() if way == "rx" and name == "open_window"]
            if number:
                client.close(number[-1])
                client.request(op="settle")
            found[seed] = contents(server)
        return found

    for table in context.reports.resources("loot_table"):
        if not table.startswith(ELSEWHERE):
            context.case(table, lambda: opened(table))
