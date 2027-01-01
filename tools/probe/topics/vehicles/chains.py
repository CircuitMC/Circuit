# SPDX-License-Identifier: AGPL-3.0-only
"""Trains of carts over slopes and curves, and empty hulls on ice and in currents.

Each course is a ring of rails with one pair of slopes, or a straight climb. Four carts start one block and a bit apart,
all of one kind or led by a fuelled furnace cart. `read` gives place, motion, heading and load of every cart by its number
in the train, tick by tick. Hopper carts run above and below containers, TNT carts over powered activators on the level and
on a slope. The boats start with the same push on every slippery block, and lie in streams that run along, across and down.
Seed 1729. No block changes by chance in these courses: only the spill of a broken cart is left to luck.
"""
from probekit.scene import entities, samples

KEYS = "Pos Motion Rotation OnGround Fuel PushX PushZ fuse TransferCooldown Enabled Items".split()
Y = -60


def run(context):
    s = context.server
    s.setup("tick rate 200")
    viewer = s.join("bob")
    s.setup("gamemode spectator bob", "tp bob 20.5 -40 20.5")
    s.step(3)

    def clear():
        s.setup("?kill @e[type=!player]")
        s.step(2)
        s.setup("?kill @e[type=!player]", f"?fill 0 {Y} 0 40 {Y + 9} 40 air", f"?fill 0 {Y - 1} 0 40 {Y - 1} 40 stone")
        s.step(2)
        s.setup("?kill @e[type=!player]")
        viewer.rows()

    def read(_):
        found = {}
        for row in entities(s.ask("execute as @e[tag=probe] run data get entity @s")):
            tag = next(t for t in row["Tags"] if t != "probe")
            found[tag] = {k: row[k] for k in KEYS if k in row}
        loose = entities(s.ask("execute as @e[type=!player,tag=!probe] run data get entity @s"))
        return [found, sorted(row.get("id", "?") for row in loose)]

    def ring():
        """Level sides along x = 4 and x = 16, a hill of two blocks on the north side, a valley floor on the south."""
        a, b, n, f = 4, 20, 4, 14
        y = Y
        s.setup(f"fill 9 {y} {n} 15 {y} {n} stone", f"fill 10 {y + 1} {n} 14 {y + 1} {n} stone",
                f"fill {a + 1} {y} {n} 7 {y} {n} rail[shape=east_west]", f"setblock 8 {y} {n} rail[shape=ascending_east]",
                f"setblock 9 {y + 1} {n} rail[shape=ascending_east]", f"fill 10 {y + 2} {n} 14 {y + 2} {n} rail[shape=east_west]",
                f"setblock 15 {y + 1} {n} rail[shape=ascending_west]", f"setblock 16 {y} {n} rail[shape=ascending_west]",
                f"fill 17 {y} {n} {b - 1} {y} {n} rail[shape=east_west]",
                f"fill {a + 1} {y} {f} {b - 1} {y} {f} rail[shape=east_west]",
                f"fill {a} {y} {n + 1} {a} {y} {f - 1} rail[shape=north_south]", f"fill {b} {y} {n + 1} {b} {y} {f - 1} rail[shape=north_south]",
                f"setblock {a} {y} {n} rail[shape=south_east]", f"setblock {b} {y} {n} rail[shape=south_west]",
                f"setblock {a} {y} {f} rail[shape=north_east]", f"setblock {b} {y} {f} rail[shape=north_west]")

    def train(kinds, gap, push, ticks=160):
        clear()
        ring()
        for i, kind in enumerate(kinds):
            more = ",Fuel:400s,PushX:1d,PushZ:0d" if kind == "furnace_minecart" else ""
            s.setup(f"summon {kind} {18.5 - i * gap} {Y + .0625} 14.5 {{Tags:[probe,n{i}],Motion:[{push}d,0d,0d]{more}}}")
        return samples(s, ticks, read)

    plain = ("minecart",) * 4
    for gap in (1.0, 1.3):
        for push in (.2, .39):
            context.case(f"four carts, gap {gap}, push {push}", lambda: train(plain, gap, push))
    context.case("four chest carts", lambda: train(("chest_minecart",) * 4, 1.1, .39))
    context.case("a furnace cart pushes three", lambda: train(("minecart",) * 3 + ("furnace_minecart",), 1.1, 0))
    context.case("a furnace cart pulls three", lambda: train(("furnace_minecart",) + ("minecart",) * 3, 1.1, 0))
    context.case("two furnace carts meet", lambda: train(("furnace_minecart", "minecart", "minecart", "furnace_minecart"), 1.1, 0))

    def slope(powered, push, kind="minecart"):
        """Up five blocks and back down; `powered` rails help or brake."""
        clear()
        rail = {"plain": "rail[shape=%s]", "powered": "powered_rail[shape=%s,powered=true]", "braking": "powered_rail[shape=%s,powered=false]",
                "activator": "activator_rail[shape=%s,powered=true]", "detector": "detector_rail[shape=%s]"}[powered]
        floor = "redstone_block" if powered in ("powered", "activator") else "andesite"
        s.setup(*(f"fill {8 + i} {Y - 1} 8 {8 + i} {Y + i - 1} 8 {floor}" for i in range(5)), f"fill 13 {Y} 8 16 {Y + 4} 8 stone",
                *(f"setblock {8 + i} {Y + i} 8 {rail % 'ascending_east'}" for i in range(5)),
                f"fill 13 {Y + 5} 8 16 {Y + 5} 8 rail[shape=east_west]",
                f"fill 3 {Y} 8 7 {Y} 8 rail[shape=east_west]")
        for i in range(2):
            more = ",Fuel:400s,PushX:1d,PushZ:0d" if kind == "furnace_minecart" else ",Items:[{Slot:0b,id:stone,count:3}]" if kind == "hopper_minecart" else ""
            s.setup(f"summon {kind} {6.5 - 1.2 * i} {Y + .0625} 8.5 {{Tags:[probe,n{i}],Motion:[{push}d,0d,0d]{more}}}")
        return samples(s, 90, read)
    for powered in ("plain", "powered", "braking", "detector", "activator"):
        context.case(f"two carts up a slope of {powered} rails", lambda: slope(powered, .39))
    for kind in ("furnace_minecart", "hopper_minecart", "tnt_minecart"):
        for powered in ("plain", "activator"):
            context.case(f"two {kind}s up a slope of {powered} rails", lambda: slope(powered, .39, kind))

    def freight():
        clear()
        s.setup(f"fill 3 {Y} 8 14 {Y} 8 stone", f"setblock 6 {Y} 8 hopper",
                f"setblock 8 {Y + 2} 8 chest{{Items:[{{Slot:0b,id:dirt,count:20}}]}}", f"setblock 15 {Y + 1} 8 stone", f"setblock 10 {Y} 8 hopper",
                f"setblock 12 {Y} 8 redstone_block", f"fill 3 {Y + 1} 8 11 {Y + 1} 8 rail[shape=east_west]",
                f"setblock 12 {Y + 1} 8 activator_rail[shape=east_west]", f"fill 13 {Y + 1} 8 14 {Y + 1} 8 rail[shape=east_west]",
                f"summon hopper_minecart 4.5 {Y + 1.0625} 8.5 {{Tags:[probe,n0],Motion:[.2d,0d,0d],Items:[{{Slot:0b,id:stone,count:9}}]}}",
                f"summon hopper_minecart 3.4 {Y + 1.0625} 8.5 {{Tags:[probe,n1],Motion:[.2d,0d,0d]}}",
                f"summon item 9.5 {Y + 1.1} 8.5 {{Item:{{id:sand,count:5}},PickupDelay:0s}}")
        def look(t):
            return [read(t), [s.ask(f"data get block {x} {y} 8 Items") for x, y in ((6, Y), (8, Y + 2), (10, Y))] if t % 8 == 0 else None]
        return samples(s, 80, look)
    context.case("hopper carts between containers", freight)

    def slide(floor, push):
        clear()
        s.setup(f"fill 2 {Y - 1} 2 38 {Y - 1} 14 {floor}", f"fill 30 {Y} 2 30 {Y + 1} 14 stone")
        s.setup(*(f"summon {kind} 5.5 {Y} {4.5 + 3 * i} {{Tags:[probe,{tag}],Rotation:[{angle}f,0f],Motion:[{push}d,0d,0.05d]}}"
                  for i, (kind, tag, angle) in enumerate((("oak_boat", "along", -90), ("oak_boat", "across", 0), ("bamboo_chest_raft", "raft", 30)))))
        return samples(s, 60, read)
    for floor in ("ice", "packed_ice", "blue_ice", "slime_block", "soul_sand", "honey_block", "stone"):
        for push in (.3, 2):
            context.case(f"boats on {floor}, push {push}", lambda: slide(floor, push))

    def stream(which):
        clear()
        if which == "along":
            s.setup(f"fill 2 {Y} 6 14 {Y + 1} 10 glass", f"fill 3 {Y} 7 13 {Y + 1} 9 air", f"fill 3 {Y} 7 3 {Y} 9 water")
        elif which == "across":
            s.setup(f"fill 2 {Y} 2 14 {Y + 1} 14 glass", f"fill 3 {Y} 3 13 {Y + 1} 13 air", f"fill 3 {Y} 3 13 {Y} 3 water")
        else:
            s.setup(f"fill 2 {Y} 6 14 {Y + 6} 10 glass", f"fill 3 {Y + 4} 7 6 {Y + 5} 9 air", f"fill 7 {Y} 7 13 {Y + 5} 9 air", f"fill 3 {Y + 4} 7 3 {Y + 4} 9 water")
        s.step(80)
        at = {"along": (4.5, Y + .6, 8.5), "across": (8.5, Y + .6, 5.5), "down": (4.5, Y + 4.6, 8.5)}[which]
        s.setup(f"summon oak_boat {at[0]} {at[1]} {at[2]} {{Tags:[probe,hull],Rotation:[30f,0f]}}")
        return samples(s, 120, read)
    for which in ("along", "across", "down"):
        context.case(f"a boat in a stream {which}", lambda: stream(which))
