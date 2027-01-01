# SPDX-License-Identifier: AGPL-3.0-only
"""Random values and seedless chests use one sequence from the overworld, the Nether and the End in turn,
and the same turns again from the overworld alone after a reset. Equal rows mean one sequence for the
whole server. Then the sequence is reset from another dimension, and the server restarts between uses.
"""
from probekit.scene import data, restart

LEVELS = ("overworld", "the_nether", "the_end")
TABLE = "minecraft:chests/igloo_chest"


def run(context):
    server = context.server
    for level in LEVELS:
        server.setup(f"execute in {level} run forceload add 0 0 15 15")
    server.step(2)

    def values(levels):
        return [server.ask(f"execute in {level} run random value 1..1000000 circuit:shared") for level in levels]

    def chest(level, x):
        place = f"{x} 100 4"
        server.setup(f'execute in {level} run setblock {place} chest{{LootTable:"{TABLE}"}}')
        server.setup(f"execute in {level} run item replace block {place} container.0 with air")
        return data(server.ask(f"execute in {level} run data get block {place}"), optional=True)

    context.case("values in turn", lambda: [values(LEVELS * 2), server.ask("random reset circuit:shared"), values(("overworld",) * 6)])

    def chests():
        server.ask(f"random reset {TABLE}")
        mixed = [chest(level, 2) for level in LEVELS]
        server.ask(f"random reset {TABLE}")
        return [mixed, [chest("overworld", x) for x in (4, 6, 8)]]
    context.case("chests in turn", chests)

    def reset():
        first = values(("overworld", "the_nether"))
        server.ask("execute in the_nether run random reset circuit:shared")
        again = values(("the_end", "overworld"))
        restart(server)
        return [first, again, values(LEVELS)]
    context.case("reset elsewhere and restart", reset)
