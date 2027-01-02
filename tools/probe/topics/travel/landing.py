# SPDX-License-Identifier: AGPL-3.0-only
"""Where a new body appears when most of the ground around the world spawn is unfit. With a single
fit column among 441, eight landings on it mean that every column is tried. Without any the
result shows what remains. A radius of zero asks about the world spawn itself: in the air, in
water, inside a hill and below a roof. `below` names the block under the feet and `at` the one
around them. Every guest joins, dies and returns once. Seed 1729.
"""
import math

from probekit import ProbeError
from probekit.scene import body, packets, passed

STATES = ("air", "stone", "water", "lava", "glass", "oak_leaves", "dirt", "stone_slab", "powder_snow", "cactus", "magma_block", "ice", "barrier", "white_carpet")


def run(context):
    s = context.server
    s.setup("tick rate 100")
    guests = (f"guest{i}" for i in range(400))

    def place(name):
        player = body(s, name, "Pos Dimension Health")
        x, y, z = map(math.floor, player["Pos"])
        rows = s.answers([f"execute if block {x} {y - d} {z} {block}" for d in (0, 1) for block in STATES], asking=True)
        named = [block for block, row in zip(STATES * 2, rows) if passed(row)]
        return [player["Pos"], *named]

    def trip():
        for _ in range(4):  # a busy host sometimes drops a connection before the login ends
            name = next(guests)
            try:
                c = s.join(name)
                break
            except ProbeError:
                continue
        else:
            raise ProbeError("nobody could join")
        s.step(2)
        first = place(name)
        sent = [row[1] for row in packets(context, c.rows(), ("position",))]
        s.setup(f"kill {name}")
        c.respawn()
        s.step(2)
        second = place(name)
        c.quit()
        return {"join": first, "sent": [[p["x"], p["y"], p["z"], p["yaw"], p["pitch"]] for p in sent], "return": second}

    def ground(layout, radius, count, spawn="0 64 0"):
        s.rules(spawn_radius=radius)
        s.setup(*(f"?fill -15 {y} -15 15 {y + 30} 15 air" for y in (40, 71, 102, 133)), "fill -15 63 -15 15 63 15 stone", f"?setworldspawn {spawn}",
                *layout)
        return [trip() for _ in range(count)]

    water = "fill -15 64 -15 15 64 15 water"
    for name, layout in {
            "plain": (), "sea": (water,), "one column": (water, "setblock 7 64 -6 stone"),
            "shallow slab": ("fill -15 64 -15 15 64 15 stone_slab[type=bottom,waterlogged=true]",),
            "slabs": ("fill -15 64 -15 15 64 15 stone_slab[type=bottom]",), "lava": ("fill -15 64 -15 15 64 15 lava",),
            "grass": ("fill -15 63 -15 15 63 15 grass_block", "fill -15 64 -15 15 64 15 short_grass"),
            "carpet": ("fill -15 64 -15 15 64 15 white_carpet",), "nothing": ("fill -15 63 -15 15 63 15 air",),
            "glass roof": ("fill -15 90 -15 15 90 15 glass",), "ice": ("fill -15 64 -15 15 64 15 ice",),
            "powder snow": ("fill -15 64 -15 15 64 15 powder_snow",), "barrier roof": ("fill -15 90 -15 15 90 15 barrier",),
            "fences": ("fill -15 64 -15 15 64 15 oak_fence",), "magma": ("fill -15 63 -15 15 63 15 magma_block",)}.items():
        context.case(name, lambda: ground(layout, 10, 8 if name in ("plain", "one column") else 4))
    for name, layout in {
            "ground": (), "hill": ("fill -3 64 -3 3 70 3 stone",), "cave": ("fill -3 66 -3 3 70 3 stone",), "low roof": ("fill -3 65 -3 3 70 3 stone",),
            "air": ("fill -15 63 -15 15 63 15 air", "fill -15 50 -15 15 50 15 stone"), "nothing": ("fill -15 63 -15 15 63 15 air",),
            "sea": (water,), "deep sea": ("fill -15 64 -15 15 68 15 water",), "lava": ("fill -15 64 -15 15 64 15 lava",), "slab": ("setblock 0 64 0 stone_slab",),
            "leaves": ("setblock 0 64 0 oak_leaves[persistent=true]",), "carpet": ("setblock 0 64 0 white_carpet",)}.items():
        context.case(f"exactly on {name}", lambda: ground(layout, 0, 2))
    for radius in (1, 3, 32, 64, 200):
        context.case(f"radius {radius}", lambda: ground((), radius, 8))

    def border(size, center, radius):
        s.setup(f"worldborder center {center}", f"worldborder set {size}")
        result = ground((), radius, 8)
        s.setup("worldborder center 0 0", "worldborder set 1000")
        return result
    for size, center, radius in ((3, "0 0", 10), (8, "0 0", 10), (8, "3 0", 10), (30, "0 0", 10), (10, "40 0", 10), (1, "0.5 0.5", 10)):
        context.case(f"border {size} at {center}", lambda: border(size, center, radius))
