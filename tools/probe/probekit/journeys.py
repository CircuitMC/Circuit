# SPDX-License-Identifier: AGPL-3.0-only
"""Separate a verified column absence, a dimension command and actual portal contact."""
from . import field, population, ProbeError

NETHER = "minecraft:the_nether"


def unload(context, places, check="0 -60 0", keep=()):
    """Move all clients away. Keep can retain a distant subject while its destination unloads."""
    s = context.server
    s.setup("forceload remove all", "forceload add 1600 1600", *keep,
            *(f"tp {client.name} 1600.5 -60 1600.5" for client, _ in places))
    # Removing a ticket need not remove its entities on that turn. Keep the last active turn.
    leaving = field.measure(context, 1200, until=lambda _: not field.passed(s, f"loaded {check}"), stride=20)
    for client, _ in places:
        client.look(0, 0)
    if keep:
        leaving["retained"] = field.measure(context, 40)
    else:
        s.step(40)
    s.setup("forceload remove all")
    s.load(*context.data["world"]["load"])
    s.setup(*(f"tp {client.name} {position}" for client, position in places))
    for client, _ in places:
        client.look(0, 0)
    if not leaving["triggered"]:
        raise ProbeError(f"could not unload {check}")
    return leaving


def crossed(log):
    return any(row.get("nether") and "subject" in row.get("Tags", ()) for row in log["rows"])


def portal(s):
    """An edge of the open portal is at 12 -60 0, paired with 1 65 0 in the Nether."""
    population.load(s, NETHER, -16, -16, 3, 3)
    prefix = f"execute in {NETHER} run "
    s.setup("?" + prefix + "fill -5 64 -5 8 71 5 air", "?" + prefix + "fill -5 64 -5 8 64 5 obsidian",
            prefix + "fill 0 64 0 3 68 0 obsidian", prefix + "fill 1 65 0 2 67 0 air", prefix + "setblock 1 65 0 fire",
            "?fill 11 -61 0 14 -57 0 obsidian", "fill 12 -60 0 13 -58 0 air", "setblock 12 -60 0 fire")
    s.step(3)
    if not field.passed(s, "block 12 -60 0 nether_portal") or not field.passed(s, "block 1 65 0 nether_portal", NETHER):
        raise ProbeError("portal did not light")
