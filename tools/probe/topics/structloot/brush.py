# SPDX-License-Identifier: AGPL-3.0-only
"""World 1729. Each of six tables at seeds 3 and 17. Stop, alternate
faces, kill, drop or reload a desert well at seed 3. The pack reads before
each world tick so polling does not keep a player's brush running. Compare
the use and break counters, damage, revealed item and dust to distinguish
starting, stroking and completing a dig. A changed face or vanished item
after resumption distinguishes saved state from transient progress.
"""
from probekit.containers import WATCH, contents
from probekit.scene import body, data, drops, packets, restart
from probekit.stage import Stage

TABLES = ("desert_pyramid", "desert_well", "ocean_ruin_warm", "ocean_ruin_cold", "trail_ruins_common", "trail_ruins_rare")
LOG = "dig:log"


def prepare(context):
    lines = [f"data modify storage {LOG} rows append value {{}}",
             f"execute store result storage {LOG} rows[-1].tick int 1 run time query gametime",
             f"data modify storage {LOG} rows[-1].item set from block 0 -60 2 item",
             f"data modify storage {LOG} rows[-1].drop set from entity @e[type=item,limit=1] Item"]
    for block in ("suspicious_sand", "suspicious_gravel"):
        for dust in range(4):
            lines.append(f"execute if block 0 -60 2 {block}[dusted={dust}] run data modify storage {LOG} rows[-1].dust set value {dust}")
    for player in ("alice", "bob"):
        path = f"storage {LOG} rows[-1].{player}"
        lines.append(f"data modify {path} set value {{}}")
        lines.append(f"data modify {path}.hand set from entity {player} SelectedItem")
        for stat in ("used", "broken"):
            lines.append(f"execute store result {path}.{stat} int 1 run scoreboard players get {player} {stat}")
    context.server.pack("dig", {
        "function_tag:minecraft/tick.json": {"values": ["dig:gate"]},
        "function:dig/gate.mcfunction": "execute if score #on log matches 1 run function dig:read\n",
        "function:dig/read.mcfunction": "\n".join(lines) + "\n"})


def run(context):
    s = context.server
    s.setup("scoreboard objectives add log dummy", "scoreboard objectives add used minecraft.used:minecraft.brush",
            "scoreboard objectives add broken minecraft.broken:minecraft.brush", "tick rate 20")
    stage = Stage(context, "alice", "bob")

    def hold(c, ticks, active=True):
        c.look(0 if c.name == "alice" else 180, 36)
        c.request(op="settle")
        s.setup(f"data merge storage {LOG} {{rows:[]}}", "scoreboard players set #on log 1")
        if active:
            c.use_on(0, -60, 2, face=2 if c.name == "alice" else 3)
        s.step(ticks)
        c.send("block_dig", status=5, location={"x": 0, "y": 0, "z": 0}, face=0, sequence=0)
        c.request(op="settle")
        s.setup("scoreboard players set #on log 0")
        # Read short slices via individual indexed paths to keep replies bounded.
        trace = [data(r) for r in s.answers([f"data get storage {LOG} rows[{t}]" for t in range(ticks)], asking=True)]
        for client in stage.players.values():
            client.send("client_command", actionId="request_stats")
        seen = {name: packets(context, rows, WATCH + ("statistics", "spawn_entity", "entity_metadata"))
                for name, rows in stage.read().items()}
        return {"ticks": trace, "block": contents(s), "drops": drops(s), "views": seen}

    def dig(table, seed, action):
        nonlocal stage
        stage.clear((.5, .5), (.5, 4.5))
        block = "suspicious_sand" if table in TABLES[:3] else "suspicious_gravel"
        s.setup(f'setblock 0 -60 2 {block}{{LootTable:"minecraft:archaeology/{table}",LootTableSeed:{seed}L}}')
        for name in stage.players:
            stage.hold(name, "brush")
        s.step(3)
        a, b = stage.players.values()
        result = [contents(s), hold(a, 115 if action == "whole" else 25)]
        if action == "release":
            result.extend([hold(a, 70, False), hold(a, 110)])
        elif action == "alternate":
            for c in (b, a, b, a):
                result.append(hold(c, 25))
        elif action == "death":
            s.setup("kill alice")
            s.step(2)
            a.send("client_command", actionId="perform_respawn")
            a.request(op="settle")
            result.append(hold(b, 105))
        elif action == "fall":
            s.setup("setblock 0 -61 2 air", "setblock 0 -62 2 air")
            result.append(hold(b, 22, False))
        elif action == "restart":
            restart(s)
            s.load(0, 0, 15, 15)
            s.setup("tick rate 20")
            stage = Stage(context, "alice", "bob")
            result.extend([contents(s), hold(stage.players["bob"], 105)])
        result.append([body(s, name, "Inventory") for name in stage.players])
        return result

    for table in TABLES:
        for seed in (3, 17):
            context.case(f"{table} {seed}", lambda: dig(table, seed, "whole"))
    for action in ("release", "alternate", "death", "fall", "restart"):
        context.case(action, lambda: dig("desert_well", 3, action))
