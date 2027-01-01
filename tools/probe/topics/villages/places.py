# SPDX-License-Identifier: AGPL-3.0-only
"""One block at a time at (8, -60, 8), asked for every type of the registry from four blocks
west of it. A block that answers to no type is listed with none. The second half puts
several places around and far from the question: ties, heights, the longest distance, a
column that is not loaded, tags and places whose block is replaced in the same tick.
"""
import re

from probekit import ProbeError

STATES = ("red_bed[part=head,facing=north]", "red_bed[part=foot,facing=north]", "red_bed[part=head,facing=north,occupied=true]",
          "white_bed[part=head,facing=east]", "bell", "bell[attachment=ceiling]", "blast_furnace", "blast_furnace[lit=true]",
          "smoker", "cartography_table", "brewing_stand", "composter", "composter[level=8]", "barrel", "barrel[open=true]",
          "fletching_table", "cauldron", "water_cauldron[level=1]", "water_cauldron[level=3]", "lava_cauldron",
          "powder_snow_cauldron[level=2]", "lectern", "lectern[has_book=true]", "stonecutter", "loom", "smithing_table",
          "grindstone", "grindstone[face=ceiling]", "beehive", "beehive[honey_level=5]", "bee_nest", "nether_portal[axis=x]",
          "nether_portal[axis=z]", "lodestone", "lightning_rod", "lightning_rod[facing=down]", "lightning_rod[powered=true]", "lightning_rod[waterlogged=true]", "furnace", "crafting_table",
          "chest", "end_portal", "respawn_anchor", "campfire", "jukebox", "enchanting_table", "anvil", "target", "beacon", "conduit")


def found(lines):
    for line in lines:
        m = re.search(r"The nearest (\S+(?: \(\S+\))?) is at \[(-?\d+), (-?\d+|~), (-?\d+)\] \((\d+) blocks? away\)", line)
        if m:
            return [m[1], m[2], m[3], m[4], m[5]]
        if "Could not find a point of interest" in line:
            return None
    raise ProbeError(f"no definite answer: {lines}")


def run(context):
    server = context.server
    kinds = [str(n) for n in context.reports.names("point_of_interest_type").values()]
    states = list(STATES)
    if context.version.can("test_blocks"):
        states += ["test_block", "test_instance_block"]

    def ask(names, origin="4 -60 8"):
        return [found(a) for a in server.answers([f"execute positioned {origin} run locate poi {n}" for n in names], asking=True)]

    def clear():
        server.setup("?fill -4 -60 0 47 -50 31 air", "?kill @e[type=!player]")
        server.step(2)

    def one(state):
        server.setup("?setblock 8 -60 8 air", f"setblock 8 -60 8 {state}")
        server.step()
        answers = ask(kinds)
        return {kind: a for kind, a in zip(kinds, answers) if a}

    context.case("types", lambda: kinds)
    for state in states:
        context.case(f"block {state}", lambda: one(state))
    clear()

    def tags():
        server.setup("setblock 8 -60 8 loom", "setblock 9 -60 8 bell", "setblock 10 -60 8 beehive")
        server.step()
        rows = ask(["#acquirable_job_site", "#village", "#bee_home"])
        rows += ask(["#village"], "10 -60 8")
        server.setup("setblock 8 -60 8 stone", "setblock 8 -60 8 loom", "setblock 9 -60 8 stone")
        rows += ask(["#acquirable_job_site", "#village", "#bee_home"])
        clear()
        return rows

    context.case("tags", tags)

    def layout(cells, origin, kind="lodestone"):
        for x, y, z in cells:
            server.setup(f"setblock {x} {y} {z} lodestone")
        server.step()
        answer = ask([kind], origin)
        clear()
        return answer

    context.case("tie east west", lambda: layout([(12, -60, 8), (4, -60, 8)], "8 -60 8"))
    context.case("tie west east", lambda: layout([(4, -60, 8), (12, -60, 8)], "8 -60 8"))
    context.case("tie four sides", lambda: layout([(8, -60, 12), (12, -60, 8), (8, -60, 4), (4, -60, 8)], "8 -60 8"))
    context.case("tie four sides, placed the other way", lambda: layout([(4, -60, 8), (8, -60, 4), (12, -60, 8), (8, -60, 12)], "8 -60 8"))
    context.case("tie north south", lambda: layout([(8, -60, 4), (8, -60, 12)], "8 -60 8"))
    context.case("tie south north", lambda: layout([(8, -60, 12), (8, -60, 4)], "8 -60 8"))
    context.case("tie across columns, placed the other way", lambda: layout([(14, -60, 8), (18, -60, 8)], "16 -60 8"))
    context.case("tie down up", lambda: layout([(8, -60, 8), (8, -50, 8)], "8 -55 8"))
    context.case("tie on a diagonal", lambda: layout([(5, -60, 4), (11, -60, 4), (11, -60, 12), (5, -60, 12)], "8 -60 8"))
    context.case("tie across columns", lambda: layout([(18, -60, 8), (14, -60, 8)], "16 -60 8"))
    context.case("tie up down", lambda: layout([(8, -50, 8), (8, -60, 8)], "8 -55 8"))
    context.case("higher or farther", lambda: layout([(8, -52, 8), (13, -60, 8)], "8 -60 8"))
    context.case("at the place", lambda: layout([(8, -60, 8)], "8 -60 8"))

    def far(distance, unloaded=False):
        x = 8 + distance
        server.load(x - x % 16, 0, x - x % 16 + 15, 15)
        server.setup(f"setblock {x} -60 8 lodestone")
        server.step(2)
        if unloaded:
            server.setup(f"forceload remove {x} 8")
            server.step(100)
        answer = ask(["lodestone"], "8 -60 8")
        server.load(x - x % 16, 0, x - x % 16 + 15, 15)
        server.setup(f"setblock {x} -60 8 air", f"forceload remove {x} 8")
        server.step(2)
        return answer

    for distance in (200, 255, 256, 257, 270):
        context.case(f"{distance} blocks away", lambda: far(distance))
    for distance in (100, 250):
        context.case(f"{distance} blocks away, not loaded", lambda: far(distance, True))

    def corner():
        server.load(176, 176, 191, 191)
        rows = []
        for n in (181, 189, 190):
            server.setup(f"setblock {n} -60 {n} lodestone")
            server.step()
            rows += ask(["lodestone"], "8 -60 8")
            server.setup(f"setblock {n} -60 {n} air")
        server.setup("forceload remove 176 176")
        return rows

    context.case("across a corner", corner)
    context.case("unknown type", lambda: server.ask("locate poi nothing"))
    context.case("unknown tag", lambda: server.ask("locate poi #nothing"))
