# SPDX-License-Identifier: AGPL-3.0-only
"""Replay the set actions of each 200-tick yard around a stationary survival player.
Movement here when the playerless recording stood still points to tick range. Differences
among eight copies (seed 173, one level stream, no reseeding) distinguish chance from a
missing transition. Compare ages and first changes, not the exact order of random picks.
A surviving grass block under a plant but not under a source distinguishes cover checks.
Magma can support bubbles but cannot itself be grass. The last lane records the lifetime
of a column set directly on soil, so a lost column cannot masquerade as sustained cover.
"""
from collections import defaultdict
from pathlib import Path

from probekit import ProbeError
from topics.survival.scene import Scene

ORIGINS = [(x, z) for x in (-32, 0, 32) for z in (-32, 0, 32) if x or z]


def prepare(context):
    files, context.yards = {}, {}
    for source in context.data["sources"]:
        if not source.endswith(".ctrace"):
            continue
        path = Path(__file__).parent / source
        build = defaultdict(list)
        speed = ticks = None
        for line in path.read_text().splitlines():
            words = line.split()
            if words[:2] == ["gamerule", "randomTickSpeed"]:
                speed = int(words[2])
            if words[:1] == ["ticks"]:
                ticks = int(words[1])
            if words[:1] == ["at"]:
                _, tick, action, x, y, z, block = words
                if action != "set":
                    raise ProbeError(f"unhandled action in {source}")
                build[int(tick)].append(f"setblock ~{x} ~{y} ~{z} {block}")
        if not speed or not ticks or 0 not in build:
            raise ProbeError(f"missing initial layer or clock in {source}")
        context.yards[path.stem] = (speed, ticks, build.keys())
        for tick, commands in build.items():
            files[f"function:lab/{path.stem}_{tick}.mcfunction"] = "\n".join(commands) + "\n"
    context.server.pack("lab", files)


def run(context):
    s = Scene(context, witness=False)
    s.setup("setblock 8 0 8 stone", "tp alice 8.5 1 8.5", "effect give alice saturation infinite 0 true")
    s.alice.look(0, 0)
    s.step(20)

    def reset():
        s.server.rules(random_tick_speed=0)
        for x, z in ORIGINS:
            s.setup(f"?fill {x - 6} -2 {z - 6} {x + 21} 35 {z + 21} air",
                    f"fill {x - 3} -1 {z - 3} {x + 18} -1 {z + 18} glass",
                    *(f"?fill {x + dx} 0 {z + dz} {x + endx} 1 {z + endz} glass"
                      for dx, dz, endx, endz in ((-3, -3, 18, -3), (-3, 18, 18, 18), (-3, -2, -3, 17), (18, -2, 18, 17))))
        s.step(10)
        s.setup("?kill @e[type=!player]")
        s.flush()

    def follow(ticks, speed, begin):
        s.server.rules(random_tick_speed=speed)
        log = []
        for tick in range(ticks):
            begin(tick)
            s.step()
            updates = [row[1:] for row in s.packets(s.alice.rows()) if row[0] == "block" and row[1][1] >= 0]
            if updates:
                log.append([tick, updates])
        s.server.rules(random_tick_speed=0)
        return {"origins": ORIGINS, "speed": speed, "ticks": ticks, "updates": log, "player": s.data("entity alice Pos")}

    def yard(name, speed, ticks, steps):
        reset()

        def build(tick):
            if tick in steps:
                s.setup(*(f"execute positioned {x} 0 {z} run function lab:{name}_{tick}" for x, z in ORIGINS))
                if tick == 0 and not all(s.blocks(*(f"{x} 0 {z} stone" for x, z in ORIGINS))):
                    raise ProbeError(f"missing base of {name}")
        out = follow(ticks, speed, build)
        if not out["updates"] or out["updates"][0][0] != 0:
            raise ProbeError("no first layer seen")
        return out

    for name, settings in context.yards.items():
        context.case(name, lambda: yard(name, *settings))

    def cover():
        reset()
        cells = []
        for x, z in ORIGINS:
            for dz, soil in ((2, "grass_block"), (10, "mycelium")):
                for i, kind in enumerate(("air", "water", "kelp", "seagrass", "bubble_column")):
                    a, b = x + i * 4, z + dz
                    s.setup(f"fill {a - 1} 0 {b - 1} {a + 1} 0 {b + 1} dirt",
                            f"fill {a - 1} 1 {b - 1} {a + 1} 1 {b + 1} glass",
                            f"setblock {a} 0 {b} {soil}", f"setblock {a} 1 {b} {kind}")
                    cells.append((a, b, soil, kind))
        before = s.blocks(*(f"{x} 1 {z} {kind}" for x, z, _, kind in cells))
        out = follow(160, 400, lambda tick: None)
        after = s.blocks(*(f"{x} 0 {z} {soil}" for x, z, soil, _ in cells))
        out["cover present, soil survives"] = [[*cell, initial, kept] for cell, initial, kept in zip(cells, before, after)]
        return out
    context.case("aquatic cover", cover)
