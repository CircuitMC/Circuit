# SPDX-License-Identifier: AGPL-3.0-only
"""World seed 1729. Eight independent salts 11..18 for each pair, each
direction and each seed spelling. Exclude world and sequence id on reset.
If the stacks swap with order and the sequence advances, resolve on access.
A stationary sequence and repeatable slots instead support a private seed.
Compare tags across a single restart before opening the second container.
"""
from probekit.containers import contents, open_block, sequences
from probekit.scene import body, restart

BLOCKS = ("chest", "barrel", "decorated_pot")
SEEDS = ("", ",LootTableSeed:0L", ",LootTableSeed:5L")


def pairs():
    for i, block in enumerate(BLOCKS):
        for j, suffix in enumerate(SEEDS):
            for reverse in (0, 1):
                for k in range(8):
                    number = ((i * 3 + j) * 2 + reverse) * 8 + k
                    x, z = (number % 12) * 5, (number // 12) * 5
                    yield f"pair:p{number}", block, suffix, k + 11, [(x, z), (x + 2, z)][::1 - 2 * reverse]


def prepare(context):
    entries = [{"type": "minecraft:item", "name": "minecraft:" + item, "functions": [
        {"function": "minecraft:set_count", "count": {"type": "minecraft:uniform", "min": 1, "max": 32}}]}
        for item in ("iron_ingot", "copper_ingot", "gold_ingot", "diamond")]
    context.server.pack("pair", {f"loot_table:pair/{key[5:]}.json": {
        "type": "minecraft:chest", "random_sequence": key, "pools": [{"rolls": 1, "entries": entries}]}
        for key, *_ in pairs()})


def run(context):
    s = context.server
    s.setup("tick rate 100")
    for key, block, suffix, salt, places in pairs():
        s.setup(f"random reset {key} {salt} false false",
                *(f'setblock {x} -60 {z} {block}{{LootTable:"{key}"{suffix}}}' for x, z in places))

    def snapshot():
        return {"sequences": sequences(s, "pair:"), "pairs": {
            key: [contents(s, x, -60, z) for x, z in places] for key, _, _, _, places in pairs()}}
    context.case("sealed", snapshot)
    for step in (0, 1):
        if step:
            restart(s)
            s.load(0, 0, 63, 63)
            context.case("restarted", snapshot)
        c = s.join("alice")

        def access():
            x, z = places[step]
            s.setup(f"tp alice {x+.5} -60 {z-1.5} 0 30", "item replace entity alice weapon.mainhand with brick 4")
            c.look(0, 30)
            c.request(op="settle")
            seen = open_block(context, c, x, -60, z)
            return {"packets": seen, "hand": body(s, "alice", "SelectedItem", optional=True),
                    "blocks": [contents(s, a, -60, b) for a, b in places]}

        for key, block, suffix, salt, places in pairs():
            context.case(f"{key} {block} {suffix or 'absent'} salt {salt} x={places[step][0]}", access)
        # Each pair has a private named stream. One flush captures every
        # stream immediately after its only access in this round.
        context.case(f"after round {step + 1}", snapshot)
