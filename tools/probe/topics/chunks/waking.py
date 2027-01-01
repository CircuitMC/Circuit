# SPDX-License-Identifier: AGPL-3.0-only
"""The first visible tick is a load bound. Compare it with item Age, a pig's
fall, hopper cooldown and repeater power. A missing entity in a visible column
means something different from a present but motionless one. Time zero is the
ticket change. Seed 1729, eight distant columns in one wave, followed by the
same columns without generation and a single-column control.
"""
from probekit.scene import data, passed, samples

COLUMNS = tuple(320 + 128 * i for i in range(8))


def build(i, x):
    return [f"setblock {x} -61 4 hopper{{TransferCooldown:2,Items:[{{Slot:0b,id:\"minecraft:stick\",count:8}}]}}",
            f"setblock {x} -62 4 chest", f"setblock {x} -60 8 repeater[facing=west,delay=4]",
            f"setblock {x-1} -60 8 redstone_block",
            f'summon item {x}.5 -58 3.5 {{Item:{{id:"minecraft:apple",count:1}},Tags:[i{i}],PickupDelay:32767s}}',
            f"summon pig {x}.5 -54 6.5 {{NoAI:1b,PersistenceRequired:1b,Tags:[p{i}]}}"]


def prepare(context):
    # Build in the first tick a column can be addressed, never before. The
    # command that tests an unloaded column must not generate it.
    files = {"function_tag:minecraft/tick.json": {"values": ["wake:tick"]}}
    gate = []
    for i, base in enumerate(COLUMNS):
        x = base + 4
        gate.append(f"execute if score #make{i} wake matches 1 if loaded {x} -60 4 run function wake:c{i}")
        files[f"function:wake/c{i}.mcfunction"] = "\n".join([*build(i, x), f"scoreboard players set #make{i} wake 0"]) + "\n"
    files["function:wake/tick.mcfunction"] = "\n".join(gate) + "\n"
    context.server.pack("wake", files)


def read(s, columns):
    checks = [f"execute if loaded {x} -60 4" for x in columns]
    loaded = [passed(row) for row in s.answers(checks, asking=True)]
    commands = []
    for i, base in enumerate(columns):
        if not loaded[i]:
            continue
        x = base + 4
        commands += [f"data get entity @e[tag=i{i},limit=1] Age", f"data get entity @e[tag=p{i},limit=1] Pos",
                     f"data get block {x} -61 4 TransferCooldown", f"data get block {x} -62 4 Items",
                     f"execute if block {x} -60 8 repeater[powered=true]"]
    answers = iter(s.answers(commands, asking=True)) if commands else iter(())
    return [[*(data(next(answers), optional=True) for _ in range(4)), passed(next(answers))] if here else None
            for here in loaded]


def run(context):
    s = context.server
    s.setup("scoreboard objectives add wake dummy", "tick rate 100", "setworldspawn 0 -60 0")

    def wave():
        s.setup(*(f"scoreboard players set #make{i} wake 1" for i in range(8)),
                *(f"forceload add {x} 0" for x in COLUMNS))
        return samples(s, 30, lambda t: read(s, COLUMNS))
    context.case("fresh", wave)

    def ring(columns, border):
        # Keep a ticket two chunks west for a direct 33 to 31 promotion.
        for x in COLUMNS:
            s.load(x, 0, x, 0)
        s.setup("?kill @e[type=!player]", *(f"?fill {x} -62 0 {x+15} -60 10 stone" for x in COLUMNS),
                *(f"fill {x} -60 0 {x+15} -60 10 air" for x in COLUMNS))
        s.step(21)
        s.setup("?kill @e[type=item]")
        if border:
            s.setup(*(f"forceload add {x-32} 0" for x in columns))
            s.step(10)
        s.setup(*(cmd for i, x in enumerate(columns) for cmd in build(i, x+4)),
                *(f"forceload remove {x} 0" for x in COLUMNS))
        falling = samples(s, 12, lambda t: read(s, columns))
        s.step(300)
        low = read(s, columns)
        s.setup(*(f"forceload add {x} 0" for x in columns))
        rising = samples(s, 30, lambda t: read(s, columns))
        if border:
            s.setup(*(f"forceload remove {x-32} 0" for x in columns))
        return {"fall": falling, "before": low, "rise": rising}

    context.case("reload", lambda: ring(COLUMNS, False))
    context.case("one promoted", lambda: ring(COLUMNS[:1], True))
    context.case("eight promoted", lambda: ring(COLUMNS, True))

    def spawn():
        s.setup("forceload remove all")
        s.rules(spawn_chunk_radius=2)
        s.step(100)
        result = []
        for radius, duration in ((0, 39), (3, 40), (1, 40), (2, 40)):
            s.rules(spawn_chunk_radius=radius)
            result.append([radius, samples(s, duration, lambda t: [passed(row) for row in s.answers(
                [f"execute if loaded {x*16} -60 0" for x in range(-5, 6)], asking=True)])])
        return result
    context.case("spawn ticks 1 40 80 120", spawn)
