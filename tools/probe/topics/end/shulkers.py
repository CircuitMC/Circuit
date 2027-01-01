# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 55. Eight opening and support-loss trials, 24 bullet impacts per population,
then six crystal placements. Compare player displacement with Peek and attachment changes.
Count a new UUID in the old cell only after the tagged shell actually teleports. Misses,
closed shells and lack of space cannot establish a population cap. Check each survivor on
Peaceful. A retained crystal item despite a clear pedestal implicates the intersecting
body or dragon part. The far and empty controls test the placement itself.
"""
from probekit import encounter


def prepare(context):
    encounter.prepare(context, "shulker shulker_bullet ender_dragon slime end_crystal item",
                      checks={"support": "if block 15 -61 8 stone", "neighbor": "if loaded 16 -60 8"})


def run(context):
    server = context.server
    watch = encounter.Watch(context)
    server.setup("gamemode spectator bob", "tp bob 14.5 -58 12.5", "tp alice 12.5 -60 8.5",
                 "?effect give alice resistance infinite 4 true")

    def open_shell():
        server.setup("?difficulty normal")
        watch.clear("?setblock 15 -61 8 stone", "setblock 16 -60 8 stone", "tp alice 15.5 -59 8.5")
        server.setup("summon shulker 15.5 -60 8.5 {AttachFace:0b,Peek:0b}")
        result = {"open": watch.take(100)}
        server.setup("setblock 15 -61 8 air")
        result["support"] = watch.take(24)
        server.setup("difficulty peaceful")
        result["peaceful"] = watch.take(30)
        server.setup("setblock 16 -60 8 air")
        return result

    for n in range(8):
        context.case(f"opening {n+1}", open_shell)

    def duplicate(count):
        watch.clear("tp alice 15.5 -60 14.5", "?setblock 15 -61 8 stone")
        server.setup('summon shulker 15.5 -60 8.5 {UUID:[I;2,3,4,5],Peek:100b,Tags:["parent"]}',
                     *(f"summon shulker {12+i}.5 -60 4.5 {{NoAI:1b}}" for i in range(count)))
        server.step(2)
        server.setup("summon shulker_bullet 15.5 -59.5 10.5 {Motion:[0d,0d,-1d],Target:[I;2,3,4,5],"
                     "Owner:[I;2,3,4,5],Steps:6,Dir:2,TXD:0d,TYD:0d,TZD:-1d,LeftOwner:1b}")
        return watch.take(26)

    server.setup("difficulty normal")
    for count in (0, 2, 4, 5, 6):
        for n in range(24):
            context.case(f"{count} neighbors {n+1}", lambda: duplicate(count))

    def crystal(kind, distance):
        # Peaceful also clears the children of the preceding oversized slime.
        server.setup("?difficulty peaceful")
        server.step(4)
        watch.clear("?setblock 8 -61 8 obsidian", "tp alice 6.5 -60 8.5 -90 30",
                    "item replace entity alice weapon.mainhand with end_crystal")
        server.setup("difficulty normal")
        if kind != "empty":
            data = "Size:19" if kind == "slime" else "DragonPhase:10"
            server.setup(f"summon {kind} {8.5+distance} -60 8.5 {{NoAI:1b,NoGravity:1b,{data}}}")
        server.step(2)
        watch.players["alice"].use_on(8, -61, 8, cursor=(.5, 1., .5))
        return watch.take(4)

    for kind, offsets in (("empty", (0,)), ("slime", (5, 6)), ("ender_dragon", (5, 8, 10))):
        for distance in offsets:
            context.case(f"{kind} offset {distance}", lambda: crystal(kind, distance))
