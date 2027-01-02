# SPDX-License-Identifier: AGPL-3.0-only
"""Whole entities tick by tick, kept by a data pack: with a frozen clock a player's packets make Circuit refuse reads."""
import re

from . import ProbeError, Unsupported
from .scene import data

NAME = "film"
LONGEST = 200


def tagged(rows, fields):
    """The named fields of every body with a tag, by its first one; of the others only how many of a kind there are."""
    found = {}
    for row in rows:
        if row.get("Tags"):
            found[row["Tags"][0]] = {key: row[key] for key in fields.split() if key in row}
        else:
            loose = found.setdefault("others", {})
            loose[row.get("id", "?")] = loose.get(row.get("id", "?"), 0) + 1
    return found


class Film:
    def __init__(self, server, *selectors, players=None):
        """Call this before the server starts. A crowd needs several selectors, which may overlap: Circuit holds at most
        256 KiB and 4096 tags in one storage, so every tick and selector has its own. `players` names the fields to keep
        of each player, because Circuit does not copy a whole one."""
        self.server = server
        self.players = {name: fields.split() for name, fields in (players or {}).items()}
        self.parts = range(len(selectors := selectors or ("@e[type=!player]",)))
        # The data of an entity does not say what it is. A selector with a type does, and its rows get it as `id`.
        self.kinds = [found[1] if (found := re.search(r"[\[,]type=(?:minecraft:)?(\w+)", selector)) else None for selector in selectors]
        server.pack(NAME, {f"function:{NAME}/t{t}.mcfunction": "".join(
            f"data modify storage {NAME}:t{t}_{i} e set value []\n"
            f"execute as {selector} run data modify storage {NAME}:t{t}_{i} e append from entity @s\n"
            for i, selector in enumerate(selectors)) + "".join(
            f"data modify storage {NAME}:t{t}_p {name} set value {{}}\n" + "".join(
                f"execute as {name} run data modify storage {NAME}:t{t}_p {name}.{field} set from entity @s {field}\n"
                for field in fields)
            for name, fields in self.players.items()) + f"schedule function {NAME}:t{t + 1} 1t\n" for t in range(LONGEST)})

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
            rows = self._frame(t)
            now = read(list(rows.values()))
            if not result or now != result[-1][1]:
                result.append([t, now])
        return result

    def follow(self, ticks, act=lambda t: {}, read=lambda rows: rows, begin=()):
        """[t, {**act(t), "bodies": read(entities), **players}] before the first tick and after each of `ticks` ticks,
        while act(t) sends what the clients do and returns what they were told. Identical successors are left out.
        Two more ticks pass."""
        server = self.server
        server.setup(*begin)
        told = []
        for t in range(ticks + 1):
            told.append(act(t))
            if not t:   # a command that waits for the tick would hold back what Circuit answers in act
                server.setup(f"schedule function {NAME}:t0 1t")
            server.step(1)
        server.setup(*(f"?schedule clear {NAME}:t{t}" for t in (ticks, ticks + 1, ticks + 2)))
        server.step(1)
        result = []
        for t, seen in enumerate(told):
            rows = self._frame(t)
            now = {**seen, "bodies": read(list(rows.values()))}
            if self.players:
                now |= data(server.ask(f"data get storage {NAME}:t{t}_p"))
            if not result or now != result[-1][1]:
                result.append([t, now])
        return result

    def _frame(self, t):
        found = {}
        for i, kind in enumerate(self.kinds):
            for row in self._rows(f"data get storage {NAME}:t{t}_{i} e"):
                found[str(row["UUID"])] = {**row, "id": kind} if kind else row
        return found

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
