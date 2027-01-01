# SPDX-License-Identifier: AGPL-3.0-only
"""Reproduce the TNT drop of the igloo box (world 1729, table seed 5).
Run four copies of each route. If the dropped component survives but the
placed block lacks a table, placement discards it. Distinguish unpacking
at placement, first open and break by comparing tags, credit and drops.
"""
from probekit.containers import IGLOO, contents, dig, open_block, prepare
from probekit.scene import body, drops, passed
from probekit.stage import Stage


def run(context):
    s = context.server
    s.setup("tick rate 100")
    stage = Stage(context, "alice")
    a = stage.players["alice"]

    def trial(piston, opened):
        stage.clear((.5, .5))
        s.setup("fill -7 -61 -7 7 -61 7 obsidian", "effect give alice haste infinite 255 true",
                f'setblock 0 -60 2 shulker_box{{LootTable:"{IGLOO}",LootTableSeed:5L}}',
                "summon tnt 0.5 -59 2.5 {fuse:1s}")
        s.step(3)
        result = {"dropped": drops(s)}
        box = '@e[type=item,nbt={Item:{id:"minecraft:shulker_box"}}]'
        s.setup("tp alice 0.5 -60 0.5", f"?execute as {box} run data merge entity @s {{Motion:[0d,0d,0d],PickupDelay:0s}}",
                f"?tp {box} alice")
        s.step(16)
        result["held"] = body(s, "alice", "SelectedItem Inventory", optional=True)
        if not passed(s.ask("execute if items entity alice weapon.mainhand shulker_box")):
            return result
        a.use_on(0, -61, 2, cursor=(.5, 1, .5))
        a.request(op="settle")
        s.step(2)
        result["placed"] = contents(s)
        if opened:
            result["open"] = open_block(context, a)
            result["after"] = contents(s)
        if piston:
            s.setup("setblock -1 -60 2 piston[facing=east]", "setblock -2 -60 2 redstone_block")
            s.step(5)
        else:
            stage.hold("alice", "diamond_pickaxe")
            dig(a)
        result.update(broken=drops(s), left=contents(s), events=stage.events())
        return result
    for piston in (False, True):
        for opened in (False, True):
            context.case(f"piston {piston} open {opened}", lambda: [trial(piston, opened) for _ in range(4)])
