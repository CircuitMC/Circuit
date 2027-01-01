# SPDX-License-Identifier: AGPL-3.0-only
"""Frames on both axes, a bare Nether and the opening beside a body that came through."""
import math

from . import ProbeError
from .crossing import crossing
from .scene import passed

NETHER = "execute in minecraft:the_nether run "


def frame(s, x, y, z, axis="x", level="overworld", width=2, height=3):
    """An opening of any size whose lowest corner is at x y z."""
    run = f"execute in minecraft:{level} run"
    def box(low, high, block):
        a, b = ((x + low, z), (x + high, z)) if axis == "x" else ((x, z + low), (x, z + high))
        return lambda bottom, top: f"{run} fill {a[0]} {y + bottom} {a[1]} {b[0]} {y + top} {b[1]} {block}"
    s.setup("?" + box(-1, width, "obsidian")(-1, height), box(0, width - 1, "air")(0, height - 1),
            f"{run} setblock {x} {y} {z} fire")
    if not passed(s.answers([f"execute in minecraft:{level} if block {x} {y} {z} nether_portal[axis={axis}]"])[0]):
        raise ProbeError("the frame did not light")


def bare(s, reach=19):
    """Nothing is left that holds a frame within the reach of a search."""
    tall = 32768 // (2 * reach + 1) ** 2
    s.setup("?kill @e[tag=traveller]", *(f"?{NETHER}fill {-reach} {y} {-reach} {reach} {min(y + tall - 1, 127)} {reach} air"
                                         for y in range(0, 128, tall)))


def opening(s, level, position, span=4):
    """Every portal cell of the plane in which the body stands, as its corner, size and axis."""
    x, y, z = map(math.floor, position)
    floor = 0 if level == "the_nether" else -64
    cells = [(a, b, c, axis) for axis in "xz" for b in range(max(y - span, floor), y + span + 1) for d in range(-span, span + 1)
             for a, c in [(x + d, z) if axis == "x" else (x, z + d)]]
    rows = s.answers([f"execute in minecraft:{level} if block {a} {b} {c} nether_portal[axis={axis}]"
                      for a, b, c, axis in cells], asking=True)
    found = [cell for cell, row in zip(cells, rows) if passed(row)]
    if not found:
        return None
    low, high = ([pick(cell[i] for cell in found) for i in range(3)] for pick in (min, max))
    return {"corner": low, "size": [b - a + 1 for a, b in zip(low, high)], "axis": found[0][3], "cells": len(found)}


def through(s, entry, turns=3, level="overworld", to="the_nether", span=4):
    """A body without a mind of its own touches the portal of a frame in one turn and has left in the next."""
    x, y, z, axis = entry
    at = (x + 1, y + .25, z + .5) if axis == "x" else (x + .5, y + .25, z + 1)
    s.setup(f"execute in minecraft:{level} run summon cow {at[0]} {at[1]} {at[2]} {{NoAI:1b,NoGravity:1b,Tags:[traveller],Rotation:[33f,0f]}}")
    s.step(turns)
    entry = [*entry, level]
    seen = crossing(s, "traveller").get(to)
    if not seen:
        return {"entry": entry, "stayed": crossing(s, "traveller")}
    return {"entry": entry, "body": seen, "gate": opening(s, to, seen["Pos"], span)}
