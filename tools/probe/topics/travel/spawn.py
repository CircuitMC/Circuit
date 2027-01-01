# SPDX-License-Identifier: AGPL-3.0-only
"""A single location for returns amid scattered joins implies an exact spawn.
Compare the surface below each landing to separate rejected ground from a
different sampling radius. Seed 1729, sixteen fresh players per layout, radius
ten. Record the first position sent and the settled position separately.
"""
import math

from probekit.scene import body, load, packets, passed

END = "execute in minecraft:the_end run "
SEEN = ("position", "respawn", "game_state_change", "game_event", "death_combat_event")


def run(context):
    s = context.server
    s.setup("tick rate 100", "setworldspawn 0 64 0")
    load(s, "the_end", 96, 0)
    s.setup(END + "fill 96 79 0 104 79 8 obsidian", END + "fill 96 80 0 104 84 8 air",
            END + "setblock 100 80 4 end_portal")

    def trip(name):
        c = s.join(name)
        def landing(rows):
            s.step(3)
            player = body(s, name, "Pos Dimension Health")
            x, y, z = map(math.floor, player["Pos"])
            states = ("water", "stone", "oak_leaves", "air")
            below = s.answers([f"execute if block {x} {y-1} {z} {block}" for block in states], asking=True)
            return [player, [block for block, row in zip(states, below) if passed(row)], packets(context, rows + c.rows(), SEEN)]
        first = landing([])
        s.setup(f"kill {name}")
        death = c.rows()
        c.send("client_command", actionId="perform_respawn")
        c.request(op="settle")
        second = landing(death)
        s.setup(f"{END}tp {name} 100.5 80 4.5")
        s.step(5)
        credits = c.rows()
        c.send("client_command", actionId="perform_respawn")
        c.request(op="settle")
        third = landing(credits)
        c.quit()
        return [first, second, third]

    for i, layout in enumerate(("water", "leaves", "cliff", "border")):
        def area():
            s.setup("?fill -15 64 -15 15 74 15 air", "?fill -15 63 -15 15 63 15 stone")
            if layout == "water":
                s.setup("fill 1 64 -15 15 64 15 water")
            elif layout == "leaves":
                s.setup("fill 1 64 -15 15 64 15 oak_leaves[persistent=true]")
            elif layout == "cliff":
                s.setup("fill 1 64 -15 15 72 15 stone")
            else:
                s.setup("worldborder set 14")
            return [trip(f"guest{i}_{j}") for j in range(16)]
        context.case(layout, area)
