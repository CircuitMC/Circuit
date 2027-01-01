# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 48. Four live attacks per arena, fixed incoming shots and eight bogged histories.

Match the inhale, launch and landing ticks with water, cover and shield use. A reversal with
a changed Owner is a deflection, disappearance alone is not. Compare a breeze's wind burst
with a player's at the same switches to locate the griefing gate. The last arrow before death
and subsequent poison show whether it survives the shooter. Compare shear state, drops and
feedback on both sides of a restart.
"""
from probekit import encounter


def prepare(context):
    encounter.prepare(context, "breeze bogged arrow trident wind_charge breeze_wind_charge item",
                      checks={"door": "if block 7 -60 9 oak_door[open=true]",
                              "button": "if block 9 -60 8 stone_button[powered=true]"})


def run(context):
    server = context.server
    watch = encounter.Watch(context)
    alice = watch.players["alice"]
    server.setup("gamemode spectator bob", "tp bob 12.5 -59 10.5", "time set midnight",
                 "attribute alice max_health base set 200")
    owner = encounter.uuid(server, "alice")

    def reset():
        watch.clear("?fill 0 -60 0 16 -53 16 air", "?clear alice", "?effect clear alice",
                    "?effect give alice instant_health 1 9", "tp alice 8.5 -60 14.5 180 0",
                    "setblock 7 -60 9 oak_door[half=lower]", "?setblock 7 -59 9 oak_door[half=upper]",
                    "setblock 9 -60 8 stone_button[face=floor]")

    def fight(arena):
        reset()
        if arena == "roof":
            server.setup("fill 0 -57 0 16 -57 16 stone")
        elif arena == "water":
            server.setup("fill 2 -60 1 14 -60 6 water")
        elif arena == "shield":
            server.setup("item replace entity alice weapon.mainhand with shield")
            alice.use(180, 0)
        server.setup("summon breeze 8.5 -60 3.5")
        result = watch.take(240)
        if arena == "shield":
            encounter.dig(alice, (0, 0, 0), 5)
        return result

    def impact(shot):
        reset()
        if shot.endswith("wind_charge"):
            server.setup(f"summon {shot} 8.5 -58 8.5 {{Motion:[0d,-1d,0d]}}")
        else:
            server.setup("summon breeze 8.5 -60 3.5 {NoAI:1b}",
                         f"summon {shot} 8.5 -59 6.5 {{Owner:{owner},Motion:[0d,0d,-1d]}}")
        return watch.take(20)

    for grief in (True, False):
        server.rules(mob_griefing=grief)
        for arena in ("open", "roof", "water", "shield"):
            for n in range(4):
                context.case(f"grief {grief} {arena} {n + 1}", lambda: fight(arena))
        for shot in ("arrow", "trident", "wind_charge", "breeze_wind_charge"):
            context.case(f"grief {grief} {shot}", lambda: impact(shot))

    def bogged(delay):
        reset()
        server.setup("setblock 7 -60 9 air", "summon bogged 8.5 -60 4.5")
        first = watch.take(delay)
        server.setup("?kill @e[type=bogged]")
        return {"attack": first, "after": watch.take(140)}

    for delay in (16, 24, 32, 45, 60, 90, 140, 240):
        context.case(f"kill archer at {delay}", lambda: bogged(delay))

    def shear():
        reset()
        server.setup("tp alice 8.5 -60 6.5 180 0", "item replace entity alice weapon.mainhand with shears",
                     "summon bogged 8.5 -60 4.5 {NoAI:1b,PersistenceRequired:1b}")
        result = {}
        for label in ("first", "returned"):
            result[label] = watch.take(4)
            target = next((v["entityId"] for _, k, v, *_ in result[label]["views"]["alice"]["events"]
                           if k == "spawn_entity" and v["type"] == "bogged"), None)
            if target is None:
                raise encounter.ProbeError("no archer in view")
            watch.players["alice"].send("use_entity", target=target, mouse=0, hand=0, sneaking=False)
            result[label + " shear"] = watch.take(12)
            if label == "first":
                watch.restart()
                # The client takes in the archer while it joins. Going away and coming back shows its number.
                server.setup("tp alice 300 -60 6.5")
                watch.take(4)
                server.setup("tp alice 8.5 -60 6.5 180 0")
        return result

    context.case("shears across restart", shear)
