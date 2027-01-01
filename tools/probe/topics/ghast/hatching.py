# SPDX-License-Identifier: AGPL-3.0-only
"""A change with random ticks off needs a scheduled clock. Compare the spread of
deadlines at 3 and 64. A deadline surviving a bucket or an unload belongs to the
cell. Compare the last state and the newborn under glass to test hatch clearance.

Seed 1729. Eight open and eight covered copies per speed, two player placements,
four bucket tests and a remote group of eight. The pack samples at the start of
every tick. Codes 0–3 are dry, 4–7 wet, 8 water, 9 air and 10 other.
A transition at t is the state after t completed world ticks.
"""
from probekit import ProbeError
from probekit.scene import HEARD, data, packets, passed

PODS = [(2 + i * 3, z) for z in (2, 6) for i in range(8)]
BUCKETS = [(4 + i * 4, 11) for i in range(4)]
REMOTE = [(512 + i * 3, 2) for i in range(8)]
PLACES = PODS + BUCKETS + [(4, 16), (8, 16)] + REMOTE
LOG = "hatch:log"


def prepare(context):
    # Every cell has its own short list. Never print the whole storage through the console.
    lines = []
    for i, (x, z) in enumerate(PLACES):
        where = f"{x} -60 {z}"
        lines.append(f"execute if loaded {where} run function hatch:c{i}")
    files = {"function_tag:minecraft/tick.json": {"values": ["hatch:gate"]},
             "function:hatch/gate.mcfunction": "execute if score #on hatch matches 1 run function hatch:tick\n",
             "function:hatch/tick.mcfunction": "\n".join([
                 f"execute store result storage {LOG} t int 1 run scoreboard players get #t hatch",
                 *lines, "execute as @e[type=happy_ghast,tag=!seen] run function hatch:born",
                 "scoreboard players add #t hatch 1"]) + "\n",
             "function:hatch/born.mcfunction": "\n".join([
                 "tag @s add seen", f"data modify storage {LOG} born append value {{}}",
                 f"data modify storage {LOG} born[-1].t set from storage {LOG} t",
                 *(f"data modify storage {LOG} born[-1].{p} set from entity @s {p}" for p in ("Pos", "Age", "Rotation"))]) + "\n"}
    for i, (x, z) in enumerate(PLACES):
        states = [f"dried_ghast[hydration={stage},waterlogged={wet}]" for wet in ("false", "true")
                  for stage in range(4)] + ["water", "air"]
        files[f"function:hatch/c{i}.mcfunction"] = "\n".join([
            "scoreboard players set #now hatch 10",
            *(f"execute if block {x} -60 {z} {state} run scoreboard players set #now hatch {n}"
              for n, state in enumerate(states)),
            f"execute unless score #now hatch = #c{i} hatch run function hatch:change{i}"]) + "\n"
        files[f"function:hatch/change{i}.mcfunction"] = "\n".join([
            f"scoreboard players operation #c{i} hatch = #now hatch",
            f"data modify storage {LOG} c{i} append value {{}}",
            f"data modify storage {LOG} c{i}[-1].t set from storage {LOG} t",
            f"execute store result storage {LOG} c{i}[-1].state int 1 run scoreboard players get #now hatch"]) + "\n"
    context.server.pack("hatch", files)


def run(context):
    s = context.server
    s.setup("scoreboard objectives add hatch dummy", "tick rate 1000")
    alice = s.join("alice")
    s.step(3)

    def use(x, z, tool):
        s.setup(f"tp alice {x + .5} -60 {z + 2.5} 180 30", f"item replace entity alice weapon.mainhand with {tool}")
        alice.rows()
        if tool == "dried_ghast":
            alice.use_on(x, -61, z)
        elif tool == "bucket":
            alice.look(180, 30)
            alice.use(180, 30)
        else:
            alice.use_on(x, -60, z, face=3)
        alice.request(op="settle")

    def round_(speed):
        s.load(512, 0, 543, 15)
        s.rules(random_tick_speed=speed)
        s.setup("?kill @e[type=happy_ghast]", "?kill @e[type=item]", "scoreboard players set #t hatch 0",
                f"?data merge storage {LOG} {{born:[]}}")
        for i, (x, z) in enumerate(PLACES):
            s.setup(f"?scoreboard players reset #c{i} hatch", f"?data remove storage {LOG} c{i}",
                    f"?fill {x-1} -60 {z-1} {x+1} -59 {z+1} glass", f"setblock {x} -60 {z} air",
                    f"setblock {x} -59 {z} air")
            if (x, z) in BUCKETS or z == 16:
                s.setup(f"setblock {x} -60 {z+1} air", f"setblock {x} -59 {z+1} air")
            if z == 16:
                if x == 8:
                    s.setup(f"setblock {x} -60 {z} water")
                use(x, z, "dried_ghast")
                s.setup(f"setblock {x} -60 {z+1} glass")
            else:
                stage = BUCKETS.index((x, z)) if (x, z) in BUCKETS else 3 if z == 6 or x >= 512 else 0
                s.setup(f"setblock {x} -60 {z} dried_ghast[hydration={stage},waterlogged=true]")
                if z == 6:
                    s.setup(f"setblock {x} -59 {z} glass")
        s.setup("tp alice 12.5 -56 8.5", "scoreboard players set #on hatch 1")
        heard = []
        for end, ticks in ((4000, 4000), (6000, 2000), (12000, 6000), (26001, 14001)):
            s.step(ticks)
            heard.append([end, packets(context, alice.rows(), HEARD + ("spawn_entity",))])
            if end == 4000:
                s.setup("forceload remove 512 0 543 15")
                for x, z in BUCKETS:
                    use(x, z, "bucket")
                    s.setup(f"setblock {x} -60 {z+1} glass")
            if end == 6000:
                away = not passed(s.ask("execute if loaded 512 -60 2"))
                s.load(512, 0, 543, 15)
                for x, z in BUCKETS:
                    s.setup(f"setblock {x} -60 {z+1} air")
                    use(x, z, "water_bucket")
                s.setup("tp alice 12.5 -56 8.5")
        s.setup("scoreboard players set #on hatch 0")
        cells = s.answers([f"data get storage {LOG} c{i}" for i in range(len(PLACES))], asking=True)
        history = {f"{x} {z}": data(row) for (x, z), row in zip(PLACES, cells, strict=True)}
        if any(history[f"{x} 16"][0]["state"] >= 8 for x in (4, 8)):
            raise ProbeError("missing dry or underwater player placement")
        return {"states": history, "unloaded": away, "heard through tick": heard,
                "births": data(s.ask(f"data get storage {LOG} born"))}

    for speed in (0, 3, 64):
        context.case(f"random tick speed {speed}", lambda: round_(speed))
