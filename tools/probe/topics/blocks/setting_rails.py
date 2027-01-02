# SPDX-License-Identifier: AGPL-3.0-only
"""The rail that goes away tells its neighbors, the one that comes among them, before that one takes its shape.

An ascending rail without a block to lean on may be gone by then. What stands in the cell in the same tick and later is
compared for each kind of rail, for what stood there before and for the rails beside it.
"""
from probekit.scene import passed

KINDS = ("rail", "powered_rail", "activator_rail", "detector_rail")
BEFORE = ("air", "rail[shape=east_west]", "activator_rail[shape=east_west]", "activator_rail[shape=east_west,powered=true]",
          "detector_rail[shape=east_west,powered=true]", "powered_rail[shape=north_south,powered=true]")
BESIDE = {"none": (), "north and west": ((0, -1), (-1, 0)), "east": ((1, 0),), "south and east": ((0, 1), (1, 0))}
SHAPES = ("north_south", "east_west", "ascending_east", "ascending_west", "ascending_north", "ascending_south", "south_east",
          "south_west", "north_west", "north_east")
AT = (8, -60, 8)


def standing(s):
    at = " ".join(map(str, AT))

    def is_it(block):
        return passed(s.ask(f"execute if block {at} {block}"))
    for name in ("air", "cave_air", "void_air"):
        if is_it(name):
            return name
    if is_it("water"):
        return next(f"water[level={n}]" for n in range(16) if is_it(f"water[level={n}]"))
    for kind in KINDS:
        if is_it(kind):
            shape = next(x for x in (SHAPES if kind == "rail" else SHAPES[:6]) if is_it(f"{kind}[shape={x}]"))
            return f"{kind}[shape={shape},waterlogged={str(is_it(f'{kind}[waterlogged=true]')).lower()}]"
    return "another block"


def run(context):
    s = context.server
    x, y, z = AT
    for kind in KINDS:
        for wet in ("false", "true"):
            def turns(kind=kind, wet=wet):
                result = {}
                for before in BEFORE:
                    for label, cells in BESIDE.items():
                        s.setup(f"?fill {x - 2} {y} {z - 2} {x + 2} {y + 1} {z + 2} air", f"?setblock {x} {y} {z} {before}",
                                *(f"?setblock {x + dx} {y} {z + dz} rail" for dx, dz in cells), f"?setblock {x} {y} {z} {before}")
                        s.setup(f"?setblock {x} {y} {z} {kind}[shape=ascending_north,waterlogged={wet}]")
                        now = standing(s)
                        s.step(3)
                        result[f"{before} | {label}"] = [now, standing(s)]
                return result
            context.case(f"{kind}, waterlogged {wet}", turns)

            # The block below powers only the rail that goes, which passes the power on along the line: the rails beside it
            # go dark and tell the new one.
            def line(kind=kind, wet=wet):
                result = {}
                for carrier in ("activator_rail", "powered_rail"):
                    for length in (1, 2):
                        s.setup(f"?fill {x - 2} {y} {z - 2} {x + 2} {y + 1} {z + 2} air", f"?setblock {x} {y - 1} {z} redstone_block",
                                *(f"?setblock {x + n} {y} {z} {carrier}[shape=east_west]" for n in range(length + 1)))
                        s.step(1)
                        lit = [passed(s.ask(f"execute if block {x + n} {y} {z} {carrier}[powered=true]")) for n in range(length + 1)]
                        s.setup(f"?setblock {x} {y} {z} {kind}[shape=ascending_north,waterlogged={wet}]")
                        now = standing(s)
                        dark = [passed(s.ask(f"execute if block {x + n} {y} {z} {carrier}[powered=false]")) for n in range(1, length + 1)]
                        s.step(3)
                        result[f"{carrier} | {length}"] = [lit, now, dark, standing(s)]
                        s.setup(f"?setblock {x} {y - 1} {z} grass_block")
                return result
            context.case(f"{kind}, waterlogged {wet}: in a line", line)
