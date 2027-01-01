# SPDX-License-Identifier: AGPL-3.0-only
"""Observe a tagged body on each side without letting a selector span dimensions."""
from . import ProbeError
from .scene import BODY, body, passed, portal


def crossing(s, tag, extra="", levels=("overworld", "the_nether")):
    result = {}
    for level in levels:
        who = f"@e[tag={tag},distance=0..,limit=1]"
        if passed(s.ask(f"execute in minecraft:{level} if entity {who}")):
            result[level] = body(s, who, (BODY + " " + extra).strip(), level=level)
    return result


def light(s, x, y, z, level="overworld", size=3):
    s.setup(*portal(x, y, z, level, size))
    if not passed(s.answers([f"execute in minecraft:{level} if block {x} {y} {z} nether_portal"])[0]):
        raise ProbeError("the frame did not light")
