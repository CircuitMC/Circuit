# SPDX-License-Identifier: AGPL-3.0-only
"""Whole entities tick by tick, kept by a data pack: with a frozen clock a player's packets make Circuit refuse reads."""
from .scene import data

NAME = "film"


class Film:
    def __init__(self, server, selector="@e[type=!player]"):
        """Call this before the server starts."""
        self.server = server
        server.pack(NAME, {
            f"function:{NAME}/tick.mcfunction":
                f"data modify storage {NAME}:log r append value {{e:[]}}\n"
                f"execute as {selector} run data modify storage {NAME}:log r[-1].e append from entity @s\n"
                f"schedule function {NAME}:tick 1t\n"})

    def record(self, ticks, read=lambda rows: rows, begin=(), keep=None):
        """[tick, read(entities)] after each of `ticks` ticks that follow the commands `begin`. Identical successors
        are left out, and ticks that `keep` does not name. Two more ticks pass."""
        server = self.server
        server.setup(f"data modify storage {NAME}:log r set value []", *begin, f"schedule function {NAME}:tick 1t")
        server.step(ticks + 1)
        server.setup(f"schedule clear {NAME}:tick")
        ticks = [t for t in range(1, ticks + 1) if not keep or t in keep]
        server.step(1)   # Circuit applies what was said since the last tick
        result = []
        for t, lines in zip(ticks, server.answers([f"data get storage {NAME}:log r[{t}].e" for t in ticks], asking=True)):
            now = read(data(lines))
            if not result or now != result[-1][1]:
                result.append([t, now])
        return result
