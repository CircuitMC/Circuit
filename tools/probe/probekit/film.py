# SPDX-License-Identifier: AGPL-3.0-only
"""Whole entities tick by tick, kept by a data pack: with a frozen clock a player's packets make Circuit refuse reads."""
from . import ProbeError, Unsupported
from .scene import data

NAME = "film"
LONGEST = 200


class Film:
    def __init__(self, server, *selectors):
        """Call this before the server starts. A crowd needs several selectors, which may overlap: Circuit holds at most
        256 KiB and 4096 tags in one storage, so every tick and selector has its own."""
        self.server = server
        self.parts = range(len(selectors := selectors or ("@e[type=!player]",)))
        server.pack(NAME, {f"function:{NAME}/t{t}.mcfunction": "".join(
            f"data modify storage {NAME}:t{t}_{i} e set value []\n"
            f"execute as {selector} run data modify storage {NAME}:t{t}_{i} e append from entity @s\n"
            for i, selector in enumerate(selectors)) + f"schedule function {NAME}:t{t + 1} 1t\n" for t in range(LONGEST)})

    def record(self, ticks, read=lambda rows: rows, begin=(), keep=None):
        """[tick, read(entities)] after each of `ticks` ticks that follow the commands `begin`. Identical successors
        are left out, and ticks that `keep` does not name. Two more ticks pass."""
        server = self.server
        server.setup(*begin, f"schedule function {NAME}:t0 1t")
        server.step(ticks + 1)
        server.setup(*(f"?schedule clear {NAME}:t{t}" for t in (ticks, ticks + 1, ticks + 2)))
        server.step(1)   # Circuit applies what was said since the last tick
        result = []
        for t in range(1, ticks + 1):
            if keep and t not in keep:
                continue
            rows = {str(row["UUID"]): row for i in self.parts for row in self._rows(f"data get storage {NAME}:t{t}_{i} e")}
            now = read(list(rows.values()))
            if not result or now != result[-1][1]:
                result.append([t, now])
        return result

    def _rows(self, question):
        try:
            lines = self.server.ask(question)
            rows = data(lines)
            if not isinstance(rows, list):
                raise ProbeError(f"{question}: {len(lines)} lines, {str(lines)[:600]}")
            return rows
        except Unsupported:   # too long for one answer of Circuit
            rows = []
            while (row := data(self.server.ask(f"{question}[{len(rows)}]"), optional=True)) is not None:
                rows.append(row)
            if not rows:
                raise ProbeError(f"nothing in {question}") from None
            return rows
