#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Writes a trace skeleton with independent random machines on a grid, each with a few pulses.

    random_machines.py <family> <seed> <version> [machines] [ticks] [edges] > skeleton.ctrace

Families: logic, support, fluid, sculk, store, engine, boom; mix and big stack layers of several families.
`edges` lowers the levels of most columns and raises them again. CIRCUIT_BLOCK_REPORT names the blocks.json
that the game's own data generator writes. Record the skeleton with the trace harness and with
`circuit-server --record-fixture ... --live-rules`, then run compare_machines.py on the two recordings.
"""
import json
import os
import random
import re
import sys
fam, seed, ver = sys.argv[1], int(sys.argv[2]), sys.argv[3]
N = int(sys.argv[4]) if len(sys.argv) > 4 else 49
T = int(sys.argv[5]) if len(sys.argv) > 5 else 60
R = random.Random(f"{fam}{seed}")
S, H, GAP = 6, 5, 11
if fam == "mix": GAP = 8
LAYERS = {"mix": 2, "big": 6}.get(fam, 1)
if fam == "big": GAP = 8

FAMS = ["logic"] * 4 + ["support"] * 3 + ["fluid"] * 3 + ["sculk"] + ["store"] * 3
if fam == "big": FAMS += ["engine"] * 4 + ["boom"] * 2
if fam in ("mix", "big"): N = 81 * LAYERS
side = int((N // LAYERS) ** .5 + .999)
B = json.load(open(os.environ["CIRCUIT_BLOCK_REPORT"], encoding="utf-8"))
HOR = ["north", "south", "east", "west"]; ALL = HOR + ["up", "down"]

def st(name, **p):
    props = B["minecraft:" + name].get("properties", {})
    d = next(s for s in B["minecraft:" + name]["states"] if s.get("default")).get("properties", {})
    d = {**d, **{k: str(v).lower() for k, v in p.items()}}
    for k, v in d.items():
        assert v in props[k], (name, k, v)
    return "minecraft:" + name + ("[" + ",".join(f"{k}={d[k]}" for k in sorted(d)) + "]" if d else "")

def f(opts=HOR): return R.choice(opts)
LOGIC = {
 "dust": (22, lambda: st("redstone_wire")), "stone": (16, lambda: st("stone")), "glass": (3, lambda: st("glass")),
 "slab": (2, lambda: st("stone_slab", type=R.choice(["top", "bottom"]))),
 "repeater": (7, lambda: st("repeater", facing=f(), delay=R.randint(1, 4))),
 "comparator": (5, lambda: st("comparator", facing=f(), mode=R.choice(["compare", "subtract"]))),
 "torch": (3, lambda: st("redstone_torch")), "wtorch": (3, lambda: st("redstone_wall_torch", facing=f())),
 "observer": (5, lambda: st("observer", facing=f(ALL))), "piston": (4, lambda: st("piston", facing=f(ALL))),
 "sticky": (6, lambda: st("sticky_piston", facing=f(ALL))), "slime": (4, lambda: st("slime_block")),
 "honey": (3, lambda: st("honey_block")), "rblock": (2, lambda: st("redstone_block")), "lamp": (2, lambda: st("redstone_lamp")),
 "bulb": (2, lambda: st("waxed_copper_bulb")), "note": (2, lambda: st("note_block")), "target": (2, lambda: st("target")),
 "door": (1, lambda: st("iron_trapdoor", facing=f(), half=R.choice(["top", "bottom"]))),
 "gate": (1, lambda: st("oak_fence_gate", facing=f())), "hopper": (1, lambda: st("hopper", facing=f(HOR + ["down"]))),
 "prail": (2, lambda: st("powered_rail", shape=R.choice(["north_south", "east_west"]))), "obsidian": (1, lambda: st("obsidian")),
 "dropper": (1, lambda: st("dropper", facing=f(ALL))), "crafter": (1, lambda: st("crafter")),
 "glaz": (1, lambda: st("white_glazed_terracotta", facing=f())),
}
SUPPORT = {**{k: LOGIC[k] for k in ("stone", "sticky", "piston", "slime", "honey", "observer", "dust", "repeater", "rblock", "target")},
 "carpet": (4, lambda: st("red_carpet")), "rail": (3, lambda: st("rail", shape=R.choice(["north_south", "east_west"]))),
 "arail": (2, lambda: st("activator_rail")), "ftorch": (2, lambda: st("torch")), "fwtorch": (2, lambda: st("wall_torch", facing=f())),
 "ladder": (2, lambda: st("ladder", facing=f())), "sign": (2, lambda: st("oak_wall_sign", facing=f())), "vine": (1, lambda: st("vine", south=True)),
 "lantern": (2, lambda: st("lantern", hanging=R.choice([True, False]))), "button": (3, lambda: st("stone_button", face=R.choice(["floor", "wall", "ceiling"]), facing=f())),
 "plate": (2, lambda: st("stone_pressure_plate")), "sand": (3, lambda: st("sand")), "powder": (1, lambda: st("white_concrete_powder")),
 "anvil": (1, lambda: st("anvil", facing=f())), "amethyst": (1, lambda: st("amethyst_cluster", facing=f(ALL))), "sapling": (1, lambda: st("dead_bush")),
 "chain": (1, lambda: st("chain")), "scaff": (2, lambda: st("scaffolding", distance=0)), "snow": (1, lambda: st("snow", layers=R.randint(1, 8))),
 "pot": (1, lambda: st("flower_pot")), "bell": (1, lambda: st("bell", attachment=R.choice(["floor", "single_wall", "ceiling"]), facing=f())),
 "head": (1, lambda: st("skeleton_skull")), "dripstone": (2, lambda: st("pointed_dripstone", vertical_direction=R.choice(["up", "down"]))),
 "fungus": (1, lambda: st("moss_carpet")), "twist": (1, lambda: st("cobweb")), "leaves": (1, lambda: st("oak_leaves", persistent=True)),
 "fence": (1, lambda: st("oak_fence")), "pane": (1, lambda: st("glass_pane")), "wall": (1, lambda: st("cobblestone_wall")), "stairs": (1, lambda: st("oak_stairs", facing=f())),
}
FLUID = {"stone": (14, lambda: st("stone")), "water": (5, lambda: st("water", level=0)), "lava": (2, lambda: st("lava", level=0)),
 "flow": (2, lambda: st("water", level=R.randint(1, 8))), "sticky": (4, LOGIC["sticky"][1]), "piston": (2, LOGIC["piston"][1]),
 "slab": (3, lambda: st("stone_slab", type=R.choice(["top", "bottom", "double"]), waterlogged=False)),
 "stairs": (3, lambda: st("oak_stairs", facing=f(), half=R.choice(["top", "bottom"]), waterlogged=R.random() < .3)),
 "trap": (2, lambda: st("oak_trapdoor", facing=f(), half=R.choice(["top", "bottom"]), open=R.random() < .5, waterlogged=R.random() < .3)),
 "fence": (2, lambda: st("oak_fence", waterlogged=R.random() < .5)), "torch": (1, lambda: st("torch")), "dust": (3, LOGIC["dust"][1]),
 "sand": (2, lambda: st("sand")), "powder": (3, lambda: st("white_concrete_powder")), "ice": (1, lambda: st("ice")), "blueice": (1, lambda: st("blue_ice")),
 "soul": (1, lambda: st("soul_sand")), "magma": (1, lambda: st("magma_block")), "soulsoil": (1, lambda: st("soul_soil")), "sponge": (1, lambda: st("sponge")),
 "gate": (1, LOGIC["gate"][1]), "grate": (1, lambda: st("copper_grate", waterlogged=R.random() < .5)), "leaves": (1, lambda: st("oak_leaves", persistent=True, waterlogged=R.random() < .3)),
 "sign": (1, lambda: st("oak_sign")), "ladder": (1, lambda: st("ladder", facing=f(), waterlogged=R.random() < .5)), "chest": (1, lambda: st("chest", facing=f(), waterlogged=R.random() < .5)),
 "pane": (1, lambda: st("glass_pane", waterlogged=R.random() < .5)), "wall": (1, lambda: st("cobblestone_wall")), "rail": (1, lambda: st("rail", waterlogged=R.random() < .5)),
 "fern": (1, lambda: st("fern")), "carpet": (1, lambda: st("red_carpet")), "observer": (2, LOGIC["observer"][1]), "slime": (1, LOGIC["slime"][1]), "door": (1, lambda: st("iron_trapdoor", facing=f(), waterlogged=R.random() < .5)),
 "cauldron": (1, lambda: st("cauldron")), "repeater": (1, LOGIC["repeater"][1]), "scaff": (1, lambda: st("scaffolding", distance=0)),
}
SCULK = {**{k: LOGIC[k] for k in ("dust", "stone", "repeater", "comparator", "sticky", "observer", "note", "lamp", "bulb", "gate", "door", "slime")},
 "sensor": (10, lambda: st("sculk_sensor", waterlogged=R.random() < .1)), "calib": (6, lambda: st("calibrated_sculk_sensor", facing=f())),
 "amethyst": (4, lambda: st("amethyst_block")), "wool": (4, lambda: st("white_wool")), "shrieker": (1, lambda: st("sculk_shrieker")), "wcarpet": (1, lambda: st("white_carpet")),
 "dropper": (2, LOGIC["dropper"][1]), "button": (2, lambda: st("oak_button", face="floor")), "plate": (1, lambda: st("oak_pressure_plate"))}
STORE = {**{k: LOGIC[k] for k in ("dust", "stone", "repeater", "observer", "torch")}, "comparator": (9, LOGIC["comparator"][1]),
 "hopper": (16, lambda: st("hopper", facing=f(HOR + ["down", "down"]))), "dropper": (6, LOGIC["dropper"][1]), "chest": (5, lambda: st("chest", facing=f())),
 "barrel": (4, lambda: st("barrel", facing=f(ALL))), "furnace": (3, lambda: st("furnace", facing=f())), "composter": (3, lambda: st("composter")),
 "crafter": (3, lambda: st("crafter", orientation=R.choice(B["minecraft:crafter"]["properties"]["orientation"]))),
 "shulker": (2, lambda: st("shulker_box", facing=f(ALL))), "brewer": (1, lambda: st("brewing_stand")), "jukebox": (1, lambda: st("jukebox")),
 "dispenser": (1, lambda: st("dispenser", facing=f(ALL))), "smoker": (1, lambda: st("smoker")), "bulb": (1, LOGIC["bulb"][1]), "sticky": (2, LOGIC["sticky"][1]), "trapped": (1, lambda: st("trapped_chest", facing=f()))}
ENGINE = {"slime": (14, LOGIC["slime"][1]), "honey": (8, LOGIC["honey"][1]), "sticky": (14, LOGIC["sticky"][1]), "piston": (8, LOGIC["piston"][1]),
 "observer": (16, LOGIC["observer"][1]), "rblock": (2, LOGIC["rblock"][1]), "stone": (3, LOGIC["stone"][1]), "obsidian": (1, LOGIC["obsidian"][1]), "glaz": (2, LOGIC["glaz"][1]),
 "tnt": (2, lambda: st("tnt")), "carpet": (1, SUPPORT["carpet"][1]), "rail": (1, SUPPORT["rail"][1]), "drail": (1, lambda: st("detector_rail")), "fan": (1, lambda: st("dead_tube_coral_fan", waterlogged=False)),
 "lamp": (1, LOGIC["lamp"][1]), "note": (2, LOGIC["note"][1]), "gate": (1, LOGIC["gate"][1]), "bulb": (1, LOGIC["bulb"][1]), "target": (1, LOGIC["target"][1]), "dust": (2, LOGIC["dust"][1])}
BOOM = {"tnt": (10, lambda: st("tnt")), "obsidian": (14, LOGIC["obsidian"][1]), "water": (4, FLUID["water"][1]), "dust": (8, LOGIC["dust"][1]), "stone": (6, LOGIC["stone"][1]),
 "repeater": (5, LOGIC["repeater"][1]), "sticky": (4, LOGIC["sticky"][1]), "piston": (4, LOGIC["piston"][1]), "slime": (2, LOGIC["slime"][1]), "honey": (1, LOGIC["honey"][1]),
 "observer": (3, LOGIC["observer"][1]), "slab": (2, LOGIC["slab"][1]), "sand": (2, SUPPORT["sand"][1]), "trap": (1, FLUID["trap"][1]), "fence": (1, SUPPORT["fence"][1]), "ladder": (1, FLUID["ladder"][1]),
 "dispenser": (4, lambda: st("dispenser", facing=f(ALL))), "web": (1, lambda: st("cobweb")), "glass": (2, LOGIC["glass"][1]), "chest": (1, lambda: st("chest", facing=f()))}
SETS = {"engine": ENGINE, "boom": BOOM, "logic": LOGIC, "support": SUPPORT, "fluid": FLUID, "sculk": SCULK, "store": STORE}
SLOTS = {"hopper": 5, "dropper": 9, "dispenser": 9, "chest": 27, "trapped_chest": 27, "barrel": 27, "furnace": 3, "smoker": 3, "crafter": 9, "shulker_box": 27, "brewing_stand": 5}
GOODS = ["oak_planks", "stick", "cobblestone", "iron_ingot", "wheat_seeds", "oak_log", "coal", "raw_iron", "diamond_sword", "ender_pearl", "apple", "redstone"]
STACK = {"diamond_sword": 1, "ender_pearl": 16}
out = []
late = []
for n in range(N):
    m = n % (N // LAYERS); oy = 4 + 32 * (n // (N // LAYERS))
    ox, oz = (m % side) * (S + GAP) + 2, (m // side) * (S + GAP) + 2
    sort = R.choice(FAMS) if fam in ("mix", "big") else fam
    kinds = SETS[sort]; names = list(kinds); weights = [kinds[k][0] for k in names]
    dens = R.uniform(.5, .95) if sort == "engine" else R.uniform(.35, .75)
    cells = [(x, y, z) for y in range(H) for z in range(S) for x in range(S)]
    for x, y, z in cells:            # a floor keeps dust and plants alive
        if y == 0:
            if R.random() < (.2 if sort == "engine" else .9): out.append(f"at 1 set {ox+x} {y+oy} {oz+z} {st('stone')}")
    order = [c for c in cells if c[1] and R.random() < dens * (1 - .13 * c[1])]
    R.shuffle(order)
    if R.random() < .7: order.sort(key=lambda c: c[1])
    levers = []
    for x, y, z in order:
        kind = R.choices(names, weights)[0]; state = kinds[kind][1]()
        out.append(f"at 1 set {ox+x} {y+oy} {oz+z} {state}")
        block = state[10:].split("[")[0]
        if sort == "store" and block in SLOTS:
            for slot in R.sample(range(SLOTS[block]), R.randint(0, 3)):
                g = R.choice(GOODS); out.append(f"at 1 insert {ox+x} {y+oy} {oz+z} {slot} minecraft:{g} {R.randint(1, STACK.get(g, 64))}")
        if sort == "boom" and block == "dispenser" and R.random() < .8:
            out.append(f"at 1 insert {ox+x} {y+oy} {oz+z} 4 minecraft:{R.choice(['tnt', 'tnt', 'tnt', 'water_bucket', 'bone_meal', 'arrow'])} 1")
    for k, t in enumerate(sorted(R.sample(range(4, T - 15), 5))):
        x, y, z = R.randrange(S), R.randint(1, 2), R.randrange(S)
        late.append((t, n, f"at {t} set {ox+x} {y+oy} {oz+z} " + (st("redstone_block") if k % 2 == 0 else st("air"))))
        if k % 2 == 0: last = (x, y, z)
        else: late[-1] = (t, n, f"at {t} set {ox+last[0]} {last[1]+oy} {oz+last[2]} {st('air')}")
EDGE = len(sys.argv) > 6 and sys.argv[6] == "edges"
if EDGE:   # build in loaded columns, drop most of them to lower levels, raise them again; nothing ever unloads
    out = [o.replace("at 1 ", "at 20 ", 1) for o in out]
    a, b = 45, 75
    keep = {(x, z) for x in (1, 5) for z in (1, 5)} | {(R.randrange(8), R.randrange(8)) for _ in range(6)}
    gone = [(x, z) for x in range(8) for z in range(8) if (x, z) not in keep]; R.shuffle(gone)
    def ok(t, x, z): return not a <= t + 22 <= b or (x // 16, z // 16) in keep
    late = [(t + 22, n, re.sub(r"^at \d+", f"at {t+22}", l)) for t, n, l in late if ok(t, int(l.split()[3]), int(l.split()[5]))]
    late += [(1, 0, "at 1 command forceload add 0 0 127 127")] + [(a, -1, f"at {a} command forceload remove {16*x} {16*z}") for x, z in gone]
    back = gone[:]; R.shuffle(back)
    late += [(b if i < 30 else b + 3, -1, f"at {b if i < 30 else b + 3} command forceload add {16*x} {16*z}") for i, (x, z) in enumerate(back)]
    out, late = [], [(20, i - 10**6, l) for i, l in enumerate(out)] + late
    T += 60
late.sort(key=lambda r: r[:2])
ext = side * (S + GAP) + 2
print(f"""circuit-trace 2
title Random {fam} machines {seed}
game-version {ver}
source circuit_reference
harness -
mechanisms redstone_torch
area 0 0 0 {min(ext, 127)} {15 if LAYERS == 1 else 32 * LAYERS - 14} {min(ext, 127)}
ticks {T}
changes ordered
entities observed
rng observed
""" + ("load none\nobserve 0 0 7 7\n" if EDGE else ""))
# A setup line on a container must follow its block; file order does that.
print("\n".join(out)); print(); print("\n".join(l for *_, l in late))
