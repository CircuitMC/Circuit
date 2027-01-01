# SPDX-License-Identifier: AGPL-3.0-only
"""A border between the hit and destination separates a hit check from a placement
check. Trust the inventory and actual cells even when only the witness hears the sound.
A returning source, a surviving column or propagation above the interruption imply
different fluid schedules. A sign can displace, retain or reject each kind of water.
Compare washed stacks and subsequent named draws against drops on and no roll.
The final fire-charge click has no prior blast. World seed 173, one of each fixed setup,
sixteen washes per material and rule with loot salts 0..15, independent of the level RNG.
"""
from topics.survival.scene import Scene, changes, record_draw, sequence


def run(context):
    s = Scene(context)

    def column(replacement):
        s.clear("fill 7 -60 7 9 -54 9 glass", "fill 8 -60 8 8 -54 8 water", "setblock 8 -61 8 magma_block")
        s.step(25)
        cells = [f"8 {y} 8" for y in range(-60, -53)]
        for cell in cells:
            s.require(f"block {cell} bubble_column[drag=true]")
        s.flush()
        s.setup(f"setblock 8 -60 8 {replacement}")
        states = ("bubble_column[drag=true]", "bubble_column[drag=false]", "water", "water[level=0]", replacement, "air")
        if "waterlogged" in replacement:
            states += (replacement.replace("false", "true"),)
        out = []
        for tick in range(11):
            if tick:
                s.step()
            flags = s.blocks(*(f"{cell} {state}" for cell in cells for state in states))
            out.append([tick, [[state for state, on in zip(states, flags[i:i + len(states)]) if on]
                               for i in range(0, len(flags), len(states))], s.watch()])
        return out

    for block in ("stone", "stone_slab[waterlogged=false]", "chest[waterlogged=false]"):
        context.case(f"break the column with {block}", lambda: column(block))

    def hang(fluid, wall):
        # Face east on the west support, or down on the ceiling. Open on the player's side.
        support = (7, -59, 8) if wall else (8, -58, 8)
        at = " ".join(map(str, support))
        s.clear(f"setblock {at} stone")
        if fluid == "bubble_column":
            s.setup("setblock 8 -60 8 soul_sand", "setblock 8 -59 8 water")
            s.step(25)
        else:
            s.setup("setblock 8 -60 8 stone", f"setblock 8 -59 8 {fluid}")
        s.require(f"block 8 -59 8 {fluid}")
        s.hold("oak_hanging_sign")
        s.flush()
        s.alice.use_on(*support, face=5 if wall else 0, cursor=(1, .5, .5) if wall else (.5, 0, .5))
        s.alice.request(op="settle")
        log = []
        for tick in range(9):
            if tick == 2:
                s.setup(f"setblock {at} air")
            if tick:
                s.step()
            changes(log, tick, [s.blocks(*(f"8 -59 8 {name}[waterlogged={wet}]"
                                          for name in ("oak_hanging_sign", "oak_wall_hanging_sign") for wet in ("true", "false")),
                                         "8 -59 8 water", "8 -59 8 bubble_column", "8 -59 8 seagrass"),
                                s.watch("open_sign_entity")])
        return {"states": log, "left": s.data("entity alice Inventory"), "drops": s.items()}

    for fluid in ("seagrass", "bubble_column", "water[level=3]", "water[level=0]"):
        for wall in (True, False):
            context.case(f"{'wall' if wall else 'ceiling'} sign into {fluid}", lambda: hang(fluid, wall))

    def wash(block, salt):
        s.clear("fill 7 -60 5 9 -60 9 stone", "fill 8 -60 6 8 -60 8 air")
        table = block.split("[")[0]
        if table == "wheat":
            s.setup("setblock 8 -61 8 farmland[moisture=7]")
        s.setup(f"setblock 8 -60 8 {block}", sequence(table, salt), record_draw(table))
        untouched = s.data("storage lab:draw next")
        s.require(f"block 8 -60 8 {block}")
        s.flush()
        s.setup(sequence(table, salt), "setblock 8 -60 7 water")
        log = []
        for tick in range(1, 9):
            s.step()
            changes(log, tick, [s.blocks(f"8 -60 8 {block}", "8 -60 8 water"), s.items()])
        s.setup(record_draw(table))
        return {"course": log, "draws": [untouched, s.data("storage lab:draw next")], "updates": s.watch()}

    for drops in (True, False):
        s.server.rules(tile_drops=drops)
        for block in ("torch", "redstone_wire", "wheat[age=7]"):
            context.case(f"wash {block} drops {drops}", lambda: [wash(block, salt) for salt in range(16)])

    def charge():
        s.clear("setblock 8 -60 8 stone")
        s.hold("fire_charge 2")
        s.flush()
        s.alice.use_on(8, -60, 8, cursor=(.5, 1, .5))
        heard = s.watch()
        return {"fire": s.check("block 8 -59 8 fire"), "left": s.data("entity alice Inventory"), "heard": heard}
    context.case("fire charge on stone", charge)

    def border(item, edge, back):
        # Both directions along the same ray. Reverse trials start just outside the border.
        x, yaw, support = (10.5, 90, 7) if back else (6.5, -90, 9)
        s.setup("?worldborder set 128")
        s.clear(f"tp alice {x} -60 6.5 {yaw} 0", "tp bob 6.5 -58 6.5", f"setblock {support} -59 6 stone")
        if item == "bucket":
            s.setup("setblock 8 -59 6 water")
        s.setup(f"worldborder set {2 * edge}")
        s.hold(item)
        s.alice.look(yaw, 0)
        s.flush()
        s.alice.use(yaw, 0)
        seen = s.watch()
        return {"blocks": s.blocks("8 -59 6 water[level=0]", "8 -59 6 air", f"{support} -59 6 stone"),
                "left": s.data("entity alice Inventory"), "seen": seen}

    s.setup("?worldborder center 0.0 0.0")
    for item in ("bucket", "water_bucket"):
        for back in (False, True):
            for edge in (11, 9, 8):
                direction = "west" if back else "east"
                context.case(f"{item} looking {direction} border at {edge}", lambda: border(item, edge, back))
