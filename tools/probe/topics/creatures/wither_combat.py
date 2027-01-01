# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 45. One per fixed impact, eight target draws per rotation, four rose trials per dose.

A surviving arrow or trident with no wound separates immunity from reduced damage at 150.
Contrast the same projectile with an undead Owner. Match head metadata to each player's id.
Compare a direct skull with the adjacent wall burst for contact, damage source, shield, armor,
impulse and effect length. Peaceful isolates ownerless contact. The first missing block dates
retaliation, while a blue-only hole indicates a resistance override. A later rose after the
shooter has gone distinguishes retained kill credit from immediate-hit attribution.
"""
from probekit import encounter


def prepare(context):
    encounter.prepare(context, "wither wither_skull arrow trident wind_charge skeleton cow item experience_orb",
                      blocks={"chest": "16 -59 8"},
                      checks={"bedrock": "if block 16 -60 8 bedrock", "obsidian": "if block 16 -60 7 obsidian",
                              "wet": "if block 16 -60 9 oak_slab[waterlogged=true]",
                              "rose": "if block 8 -60 8 wither_rose"})


def run(context):
    watch = encounter.Watch(context)
    server, alice = context.server, watch.players["alice"]
    owner = encounter.uuid(server, "alice")
    server.setup("gamemode spectator bob", "gamemode creative cara", "time set midnight",
                 "attribute alice max_health base set 200", "tp alice 8.5 -60 5.5",
                 "tp bob 8.5 -58 12.5", "tp cara 12.5 -60 8.5", "?fill 0 -61 0 23 -61 16 obsidian")
    server.step(65)

    def reset():
        watch.clear("?fill 4 -60 4 19 -55 13 air", "?clear alice", "?effect clear alice",
                    "?effect give alice instant_health 1 9", "tp alice 8.5 -60 6.5 0 0")

    def armor(hp, shot, undead):
        reset()
        server.setup(f"summon wither 8.5 -60 8.5 {{NoAI:1b,Health:{hp}f}}")
        if undead:
            server.setup("summon skeleton 8.5 -60 3.5 {NoAI:1b,UUID:[I;1,2,3,4]}")
        server.step(1)
        if shot == "melee":
            server.setup("item replace entity alice weapon.mainhand with diamond_sword")
            start = watch.take(15)
            target = next((v["entityId"] for _, k, v, *_ in start["views"]["alice"]["events"]
                           if k == "spawn_entity" and v["type"] == "wither"), None)
            if target is None:
                raise encounter.ProbeError("boss not visible for melee")
            alice.send("use_entity", target=target, mouse=1, sneaking=False)
        else:
            start = watch.take(0)
            source = "[I;1,2,3,4]" if undead else owner
            server.setup(f"summon {shot} 8.5 -58.6 7.1 {{Owner:{source},Motion:[0d,0d,1d]}}")
        return {"before": start, "impact": watch.take(10)}

    server.rules(mob_griefing=False)
    for hp in (151, 150, 149):
        for kind in ("melee", "arrow", "trident", "wind_charge"):
            for undead in ((False,) if kind == "melee" else (False, True)):
                context.case(f"{hp} {kind} undead {undead}", lambda: armor(hp, kind, undead))

    def targets(modes):
        reset()
        for name, mode, pos in zip(("alice", "bob", "cara"), modes, ("8.5 -60 2.5", "8.5 -60 14.5", "14.5 -60 8.5")):
            server.setup(f"?gamemode {mode} {name}", f"tp {name} {pos}", f"?effect give {name} resistance infinite 4 true")
        server.setup("summon wither 8.5 -60 8.5")
        return watch.take(100)

    roles = ["survival", "creative", "spectator"]
    for i in range(3):
        for n in range(8):
            context.case(f"target rotation {i} draw {n + 1}", lambda: targets(roles[i:] + roles[:i]))
    server.setup("?gamemode survival alice", "?gamemode spectator bob", "?gamemode creative cara")

    def skull(blue, shooter, gear, wall):
        reset()
        server.setup("tp alice 8.5 -60 8.5 180 0")
        if gear == "armor":
            server.setup("item replace entity alice armor.chest with diamond_chestplate")
        if gear == "shield":
            server.setup("item replace entity alice weapon.mainhand with shield")
            alice.use(180, 0)
        if shooter:
            server.setup("summon wither 8.5 -60 1.5 {NoAI:1b,UUID:[I;1,2,3,4]}")
        if wall:
            server.setup("setblock 9 -59 8 obsidian")
        server.step(10)
        owner_tag = ",Owner:[I;1,2,3,4]" if shooter else ""
        server.setup(f"summon wither_skull {9.5 if wall else 8.5} -58.8 4.5 "
                     f"{{Motion:[0d,0d,0.6d],dangerous:{int(blue)}b{owner_tag}}}")
        result = watch.take(24)
        if gear == "shield":
            encounter.dig(alice, (0, 0, 0), 5)
        return result

    for blue in (True, False):
        for shooter in (True, False):
            for gear in ("bare", "armor", "shield"):
                for wall in (False, True):
                    context.case(f"blue {blue} owned {shooter} {gear} wall {wall}", lambda: skull(blue, shooter, gear, wall))
    server.setup("difficulty peaceful")
    context.case("peaceful ownerless", lambda: skull(False, False, "bare", False))
    server.setup("difficulty normal", "gamemode spectator alice")

    def breakage(shot):
        reset()
        server.setup("setblock 16 -60 8 bedrock", "setblock 16 -60 7 obsidian",
                     "setblock 16 -60 9 oak_slab[waterlogged=true]",
                     'setblock 16 -59 8 chest{Items:[{Slot:0b,id:"minecraft:apple",count:3}]}')
        if shot == "wound":
            server.setup("summon wither 15.5 -60 8.5 {NoGravity:1b}", "damage @e[type=wither,limit=1] 2 generic")
        else:
            server.setup(f"summon wither_skull 13.5 -59.5 7.5 {{Motion:[0.6d,0d,0d],dangerous:{int(shot == 'blue')}b}}")
        return watch.take(36)

    for grief in (False, True):
        server.rules(mob_griefing=grief)
        for shot in ("wound", "blue", "ordinary"):
            context.case(f"{shot} grief {grief}", lambda: breakage(shot))

    def rose(health):
        reset()
        server.setup("?fill 6 -61 6 10 -61 10 grass_block", "summon wither 8.5 -60 2.5 {NoAI:1b,UUID:[I;1,2,3,4]}",
                     f"summon cow 8.5 -60 8.5 {{NoAI:1b,Health:{health}f}}",
                     "summon wither_skull 8.5 -59 5.5 {Motion:[0d,0d,0.6d],Owner:[I;1,2,3,4]}")
        result = {"impact": watch.take(14)}
        server.setup("?kill @e[type=wither]")
        result["later"] = watch.take(220)
        return result

    server.rules(mob_griefing=False)
    for health in (1, 9, 10):
        for n in range(4):
            context.case(f"rose health {health} {n + 1}", lambda: rose(health))
