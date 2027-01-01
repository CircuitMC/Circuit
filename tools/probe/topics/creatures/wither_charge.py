# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 44. Three charge histories, 24 construction controls, six kills and two custom bars.

Count a construction only if the blocks disappear and a boss appears. A skull left on the
support, ejected or retained by a dispenser distinguishes placement from pattern rejection.
Align Invul and Health with metadata, bar and explosion for both viewers. A reset on rejoin
or restart implies separate tracking or persistence work. XP only for credited kills, a star
after 6000 ticks or while loot is off each need a separate drop rule. Compare the operator's
chat with the other operator's, then the order of adds on login with offline membership.
"""
from probekit import encounter


def prepare(context):
    encounter.prepare(context, "wither wither_skull item experience_orb",
                      checks={"body": "if block 8 -60 8 soul_soil", "middle": "if block 8 -58 8 wither_skeleton_skull"})


def run(context):
    watch = encounter.Watch(context)
    server = context.server

    def reset():
        server.setup("?difficulty normal", "?gamemode spectator bob", "?gamemode survival alice",
                     "?clear alice", "?effect give alice resistance infinite 4 true")
        watch.clear("?fill 3 -60 3 14 -54 14 air", "?fill 0 -61 0 16 -61 16 obsidian",
                    "tp bob 8.5 -58 14.5", "tp alice 8.5 -60 11.5 180 0")

    def build(direction, method, peaceful=False):
        reset()
        if peaceful:
            server.setup("difficulty peaceful")
        dx, dz = direction
        x, z = 8 + dx, 8 + dz
        server.setup("setblock 8 -60 8 soul_soil", "setblock 8 -59 8 soul_sand",
                     f"setblock {8-dx} -59 {8-dz} soul_soil", f"setblock {x} -59 {z} soul_sand",
                     f"setblock {8-dx} -58 {8-dz} wither_skeleton_skull", "setblock 8 -58 8 wither_skeleton_skull",
                     f"tp alice {x + .5 - 3*dz} -60 {z + .5 + 3*dx}",
                     "item replace entity alice weapon.mainhand with wither_skeleton_skull")
        if method == "wall":
            server.setup(f"setblock {x+dz} -58 {z-dx} stone")
        if method == "dispenser":
            server.setup(f'setblock {x} -57 {z} dispenser[facing=down]{{Items:[{{Slot:0b,id:"minecraft:wither_skeleton_skull",count:1}}]}}')
        server.step(2)
        watch.discard()
        if method == "dispenser":
            server.setup(f"setblock {x} -56 {z} redstone_block")
        elif method == "wall":
            side = {(1, 0): 3, (-1, 0): 2, (0, 1): 4, (0, -1): 5}[direction]
            watch.players["alice"].use_on(x + dz, -58, z - dx, face=side, cursor=(.5 - dz/2, .5, .5 + dx/2))
        else:
            watch.players["alice"].use_on(x, -59, z, cursor=(.5, 1., .5))
        result = watch.take(8)
        if method == "dispenser":
            result["dispenser"] = encounter.data(server, f"block {x} -57 {z}")
        return result

    def charge(action):
        result = {"start": build((1, 0), "hand"), "early": watch.take(76)}
        if not result["early"]["frames"][-1].get("wither"):
            raise encounter.ProbeError("no constructed boss")
        if action == "kill":
            server.setup("kill @e[type=wither]")
        if action == "restart":
            watch.restart()
        if action == "travel":
            encounter.travel(watch, "bob", "the_nether", "8.5 80 8.5")
        result["middle"] = watch.take(60)
        if action == "travel":
            encounter.travel(watch, "bob", "overworld", "8.5 -58 14.5")
        result["late"] = watch.take(110)
        return result

    for action in ("travel", "kill", "restart"):
        context.case(f"charge {action}", lambda: charge(action))
    for direction in ((1, 0), (-1, 0), (0, 1), (0, -1)):
        for method in ("hand", "wall", "dispenser"):
            for peaceful in (False, True):
                context.case(f"{direction} {method} peaceful {peaceful}", lambda: build(direction, method, peaceful))

    def star(credit, mode):
        reset()
        server.rules(mob_loot=mode != "no loot")
        if mode == "full":
            encounter.full(server, "alice")
        server.setup("tp alice 8.5 -60 15.5", "summon wither 8.5 -60 8.5 {NoAI:1b,Health:1f}")
        server.step(2)
        server.setup("damage @e[type=wither,limit=1] 100 player_attack by alice" if credit else "kill @e[type=wither]")
        result = {"death": watch.take(30)}
        if mode == "full":
            watch.restart()
            result["returned"] = watch.take(5)
            server.step(5900)
            result["expiry"] = watch.take(120)
        server.setup("tp alice 8.5 -60 8.5")
        result["pickup"] = watch.take(16)
        return result

    for mode in ("empty", "full", "no loot"):
        for credit in (True, False):
            context.case(f"{mode} player credit {credit}", lambda: star(credit, mode))

    def bars():
        reset()
        server.setup("op alice", "op bob", 'bossbar add t:z "Last"', 'bossbar add t:a "First"',
                     "bossbar set t:z players @a", "bossbar set t:a players @a")
        result = {"initial": watch.take(1)}
        for field in ("max", "visible", "players"):
            watch.players["alice"].send("chat_command", command=f"bossbar get t:z {field}")
            result[field] = watch.take(1, chat=True)
        watch.leave("bob")
        server.step(5)
        server.setup("bossbar set t:z players alice")
        watch.join("bob")
        result["rejoin"] = watch.take(3)
        server.setup("bossbar set t:z players @a")
        watch.restart()
        result["restart"] = watch.take(3)
        return result
    context.case("operators and membership", bars)
