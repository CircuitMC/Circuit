# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 58. Retain the west column, with and without an explicit east ticket.
One of each fixed setup, eight attachment trials and sixteen fruit uses per ticket choice.

Read west/east/further before interpreting a difference. Continued loading is inconclusive.
A failed construction with a retained skull differs from an ejected one. Compare the first
lost material and drops with griefing off and on. Check the shulker's face and position,
the cage's delay and pig location, and both halves of the carpet before and after loading.
For fruit count only consumption at the edge. The arriving player can load the destination
before the last bite. Only an actual unloaded candidate can test the destination filter.
"""
from probekit import encounter


def prepare(context):
    encounter.prepare(context, "wither shulker pig item experience_orb",
                      blocks={"device": "15 -60 8", "dispenser": "15 -57 8", "chest": "16 -59 8"},
                      checks={"west": "if loaded 15 -60 8", "east": "if loaded 16 -60 8",
                              "further": "if loaded 32 -60 8", "air": "if block 15 -60 8 air",
                              "upper": "if block 15 -59 8 pale_moss_carpet",
                              "skull": "if block 15 -58 8 wither_skeleton_skull",
                              "bedrock": "if block 16 -60 8 bedrock", "obsidian": "if block 16 -60 7 obsidian",
                              "wet": "if block 16 -60 9 oak_slab[waterlogged=true]"})


def run(context):
    watch = encounter.Watch(context)
    server = context.server
    server.setup("tp alice -500.5 -60 8.5", "time set noon")
    watch.players["alice"].look(0, 0)

    def stage(kind):
        if kind == "build":
            return ["setblock 15 -60 8 soul_soil", "fill 14 -59 8 16 -59 8 soul_sand",
                    "setblock 14 -58 8 wither_skeleton_skull", "setblock 16 -58 8 wither_skeleton_skull",
                    'setblock 15 -57 8 dispenser[facing=down]{Items:[{Slot:0b,id:"minecraft:wither_skeleton_skull",count:1}]}']
        if kind.startswith("wound"):
            return ["setblock 16 -60 8 bedrock", "setblock 16 -60 7 obsidian",
                    "setblock 16 -60 9 oak_slab[waterlogged=true]",
                    'setblock 16 -59 8 chest{Items:[{Slot:0b,id:"minecraft:apple",count:3}]}']
        if kind == "cage":
            return ['setblock 15 -60 8 spawner{Delay:2000s,RequiredPlayerRange:0s,SpawnCount:1s,SpawnRange:1s,'
                    'SpawnData:{entity:{id:"minecraft:pig",Pos:[16.5d,-60d,8.5d]}}}']
        if kind == "shell":
            return ["setblock 16 -60 8 stone"]
        if kind == "fruit":
            return ["item replace entity alice weapon.mainhand with chorus_fruit 2"]
        y = -59 if kind == "upper" else -60
        piston = [f"setblock 14 {y} 8 piston[facing=east]"]
        if kind == "resin":
            return piston + ["setblock 16 -60 8 stone", "setblock 15 -60 7 stone",
                             "setblock 15 -60 8 resin_clump[down=true,north=true,east=true]"]
        if kind in ("upper", "lower"):
            return piston + ["fill 16 -60 8 16 -59 8 stone",
                             "setblock 15 -60 8 pale_moss_carpet[bottom=true,east=tall]",
                             "?setblock 15 -59 8 pale_moss_carpet[bottom=false,east=low]"]
        return piston + [f"setblock 15 -60 8 leaf_litter[segment_amount={kind}]"]

    def trial(kind, both):
        server.rules(mob_griefing=kind != "wound protected")
        watch.clear("?fill 10 -60 4 20 -53 12 air", "?fill 10 -61 4 20 -61 12 grass_block", *stage(kind))
        server.setup("forceload remove all", "forceload add 15 8" + (" 16 8" if both else ""))
        try:
            server.step(140)
            result = {"before": watch.take(2)}
            if kind == "build":
                server.setup("setblock 15 -56 8 redstone_block")
            elif kind.startswith("wound"):
                server.setup("summon wither 15.5 -60 8.5 {NoGravity:1b}", "damage @e[type=wither,limit=1] 2 generic")
            elif kind == "shell":
                server.setup("summon shulker 15.5 -60 8.5 {AttachFace:0b,Peek:0b}")
                result["attached"] = watch.take(3)
                server.setup("setblock 15 -61 8 air")
            elif kind == "cage":
                server.setup("data merge block 15 -60 8 {Delay:0s}")
            elif kind == "fruit":
                watch.players["alice"].use(0, 0)
                result["approach"] = watch.take(20)
                server.setup("tp alice 15.5 -60 8.5")
            else:
                server.setup(f"setblock 13 {-59 if kind == 'upper' else -60} 8 redstone_block")
            result["event"] = watch.take(40)
        finally:
            server.setup("forceload remove all")
            server.load(-16, -16, 47, 47)
        result["restored"] = watch.take(12)
        if kind == "fruit":
            server.setup("tp alice -500.5 -60 8.5")
            watch.players["alice"].look(0, 0)
        return result

    kinds = ["build", "wound", "wound protected", "cage", "resin", "lower", "upper"]
    if context.version.can("spring_plants"):
        kinds += ["3", "4"]
    for both in (True, False):
        for kind in kinds + ["shell", "fruit"]:
            for n in range({"shell": 8, "fruit": 16}.get(kind, 1)):
                context.case(f"east ticket {both} {kind} {n + 1}", lambda: trial(kind, both))
