# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 51, each harvest under three inventory/drop controls, eight dawn/dusk cycles,
sixteen placements and sixteen fertilizer uses per plant. Litter, bush and dry grass require
spring plants. The full hand control holds cobblestone in the last slot. Compare stacks with the number of faces or segments and check both halves.
Waterlogging without a drop differs from washing away. Flower, sound and particle order
on either side of the wall tests propagation. Observer output dates neighbor changes,
not the internal random draws or intermediate writes that require a harness recording.
"""
from probekit import encounter


def prepare(context):
    encounter.prepare(context, "item",
                      checks={"bare": "if block 15 -60 8 air", "top": "if block 15 -59 8 air",
                              "wet": "if block 15 -60 8 resin_clump[waterlogged=true]",
                              "extended": "if block 14 -60 8 piston[extended=true]",
                              "open": "if block 15 -60 9 open_eyeblossom",
                              "potted": "if block 17 -60 8 potted_open_eyeblossom"})


def run(context):
    watch = encounter.Watch(context)
    server, alice = context.server, watch.players["alice"]
    server.setup("gamemode spectator bob", "tp bob 18.5 -59 10.5", "tp alice 15.5 -60 11.5 180 30")
    spring = context.version.can("spring_plants")

    def reset():
        watch.clear("?fill 10 -60 3 22 -54 14 air", "?fill 10 -61 3 22 -61 14 grass_block",
                    "?clear alice", "tp alice 15.5 -60 11.5 180 30")

    def harvest(plant, how, mode):
        reset()
        server.rules(tile_drops=mode != "no drops")
        if mode == "full":
            encounter.full(server, "alice")
        y = -59 if plant == "upper" else -60
        if plant == "resin":
            server.setup("setblock 15 -60 7 stone", "setblock 16 -60 8 stone",
                         "setblock 15 -60 8 resin_clump[down=true,east=true,north=true]")
        elif plant in ("lower", "upper"):
            server.setup("fill 16 -60 8 16 -59 8 stone", "setblock 15 -60 8 pale_moss_carpet[bottom=true,east=tall]",
                         "?setblock 15 -59 8 pale_moss_carpet[bottom=false,east=low]")
        else:
            server.setup(f"setblock 15 -60 8 leaf_litter[segment_amount={plant}]")
        if how == "piston":
            server.setup(f"setblock 14 {y} 8 piston[facing=east]")
        if how == "shears":
            server.setup("item replace entity alice weapon.mainhand with shears")
        server.step(3)
        result = {"before": watch.take(0)}
        if how == "piston":
            server.setup(f"setblock 13 {y} 8 redstone_block")
        elif how == "water":
            server.setup(f"setblock 14 {y} 8 water")
        else:
            encounter.dig(alice, (15, y, 8))
            result["mining"] = watch.take(24)
            encounter.dig(alice, (15, y, 8), 2)
        result["after"] = watch.take(36)
        return result

    for plant in ["resin", "lower", "upper"] + (["3", "4"] if spring else []):
        for how in ("hand", "shears", "piston", "water"):
            for mode in ("normal", "full", "no drops"):
                context.case(f"{plant} {how} {mode}", lambda: harvest(plant, how, mode))

    def flowers():
        reset()
        server.setup("time set noon", "fill 16 -60 4 16 -56 12 stone",
                     *(f"setblock {x} -60 {z} {pot}closed_eyeblossom"
                       for x in (14, 15, 17, 18) for z, pot in ((6, ""), (8, "potted_" if x % 2 else ""), (9, ""))))
        server.rules(random_tick_speed=80)
        server.setup("time set 14000")
        dusk = watch.take(220)
        server.setup("time set 500")
        dawn = watch.take(220)
        server.rules(random_tick_speed=0)
        return {"dusk": dusk, "dawn": dawn}

    server.rules(tile_drops=True)
    for n in range(8):
        context.case(f"wall {n + 1}", flowers)

    def growth(kind):
        reset()
        server.setup("setblock 16 -60 8 observer[facing=west]", "setblock 17 -60 8 piston[facing=south]",
                     "fill 15 -60 7 15 -59 7 stone", "setblock 14 -60 8 stone_slab")
        if kind == "carpet":
            server.setup("item replace entity alice weapon.mainhand with pale_moss_carpet")
            alice.use_on(15, -61, 8, cursor=(.5, 1., .5))
        else:
            server.setup(f"setblock 15 -60 8 {kind}", "item replace entity alice weapon.mainhand with bone_meal")
            server.step(8)
            alice.use_on(15, -60, 8)
        return watch.take(18)

    for kind in ["carpet"] + (["bush", "short_dry_grass", "tall_dry_grass"] if spring else []):
        for n in range(16):
            context.case(f"{kind} {n + 1}", lambda: growth(kind))
