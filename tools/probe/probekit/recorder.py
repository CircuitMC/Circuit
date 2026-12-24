# SPDX-License-Identifier: AGPL-3.0-only
"""Samples entities inside the tick, so that the wall clock and the console never matter.

A data pack function runs at the start of every tick, before entities move, and appends the wanted
fields of every tagged entity to a command storage, which is read from the saved world afterwards.
"""
from collections import defaultdict

from . import ProbeError, nbt

NAME = "probe"


class TickRecorder:
    def __init__(self, server, fields, selector=f"@e[tag={NAME}]"):
        """`fields` maps a short key to a path in the entity's data; call this before the server starts."""
        self.server = server
        log = f"data modify storage {NAME}:log"
        server.pack(NAME, {
            f"function_tag:minecraft/tick.json": {"values": [f"{NAME}:gate"]},
            f"function:{NAME}/gate.mcfunction": 
                f"execute if score #on {NAME} matches 1 if score #t {NAME} < #end {NAME} run function {NAME}:tick\n",
            f"function:{NAME}/tick.mcfunction":
                f"scoreboard players add #t {NAME} 1\n"
                f"execute store result storage {NAME}:log t int 1 run scoreboard players get #t {NAME}\n"
                f"execute as {selector} run function {NAME}:sample\n",
            f"function:{NAME}/sample.mcfunction": "\n".join([
                f"data modify storage {NAME}:now e set from entity @s",
                f"{log} r append value {{}}",
                f"{log} r[-1].t set from storage {NAME}:log t",
                f"execute store result storage {NAME}:log r[-1].i int 1 run scoreboard players get @s {NAME}",
                *(f"{log} r[-1].{key} set from storage {NAME}:now e.{path}" for key, path in fields.items())]) + "\n",
        })

    def prepare(self):
        """After the start, with a frozen clock."""
        self.server.setup(f"scoreboard objectives add {NAME} dummy", f"scoreboard players set #t {NAME} 0",
                          f"scoreboard players set #on {NAME} 0")

    def summon(self, entities):
        """`entities`: (number, type, (x, y, z), data without tags). The number identifies its samples."""
        commands = []
        for number, kind, place, data in entities:
            where = " ".join(f"{value:.6f}" for value in place)
            commands += [f'summon {kind} {where} {{Tags:["{NAME}","{NAME}_new"]{"," + data if data else ""}}}',
                         f"scoreboard players set @e[tag={NAME}_new] {NAME} {number}",
                         f"tag @e[tag={NAME}_new] remove {NAME}_new"]
        for start in range(0, len(commands), 300):
            self.server.setup(*commands[start:start + 300])

    def record(self, ticks, begin=lambda: None):
        """Samples exactly `ticks` ticks and returns {number: [sample, ...]}. `begin` acts before the first.
        The time of a sample, t, counts from 1. A sprint may run a tick more than asked, so the pack counts."""
        server = self.server
        server.setup(f"scoreboard players set #t {NAME} 0", f"scoreboard players set #end {NAME} {ticks}",
                     f"scoreboard players set #on {NAME} 1")
        begin()
        server.sprint(ticks + 2)
        server.setup(f"scoreboard players set #on {NAME} 0")
        server.answers(["save-all flush"])
        path = server.world / server.version.path("command_storage").format(namespace=NAME)
        if not path.is_file():
            raise ProbeError("the recorder's storage was not saved")
        rows = nbt.read(path)["data"]["contents"].get("log", {}).get("r", [])
        server.setup(f"?data remove storage {NAME}:log r")
        result = defaultdict(list)
        for row in rows:
            result[row.pop("i")].append(row)
        return dict(result)
