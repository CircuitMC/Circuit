# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 46. An elder guardian in a tank, next to an ordinary one.

`curse` dates mining fatigue and its game event for a player in and out of range, in survival, creative and with a
longer effect already. `beam` compares both kinds: the ticks from the target in the metadata to the damage, its
amount with and without armor, and what a broken line of sight does. `thorns` strikes at rest and while it swims.
"""
from probekit import encounter


def prepare(context):
    encounter.prepare(context, "elder_guardian guardian item experience_orb")


def run(context):
    watch = encounter.Watch(context)
    server = context.server

    def reset(alice="8.5 -58 14.5", mode="survival"):
        server.setup("?gamemode spectator bob", f"?gamemode {mode} alice", "?clear alice", "?effect clear alice",
                     "?effect give alice instant_health 1 10 true", "?effect give alice water_breathing infinite 0 true")
        watch.clear("?fill -2 -60 -2 18 -51 18 glass", "?fill -1 -60 -1 17 -52 17 water", f"tp alice {alice} 180 0",
                    "tp bob 8.5 -45 20.5 180 40")

    def curse(place, mode="survival", effect=None):
        reset(place, mode)
        if effect:
            server.setup(f"effect give alice mining_fatigue {effect}")
        server.setup("summon elder_guardian 8.5 -56 8.5 {NoAI:0b,PersistenceRequired:1b}")
        return [watch.take(400) for _ in range(4)]
    for name, *how in (("near", "8.5 -40 30.5", "creative"), ("far", "8.5 -40 56.5", "creative"), ("beyond", "8.5 -40 62.5", "creative"),
                       ("longer already", "8.5 -40 30.5", "creative", "600 3"), ("weaker already", "8.5 -40 30.5", "creative", "600 0"),
                       ("short already", "8.5 -40 30.5", "creative", "30 2"), ("spectator", "8.5 -40 30.5", "spectator")):
        context.case(f"curse {name}", lambda: curse(*how))

    def beam(kind, armor=False, block=False):
        reset()
        if armor:
            server.setup(*(f"item replace entity alice armor.{slot} with diamond_{piece}"
                           for slot, piece in (("head", "helmet"), ("chest", "chestplate"), ("legs", "leggings"), ("feet", "boots"))))
        server.setup(f"summon {kind} 8.5 -57 5.5 {{PersistenceRequired:1b}}", "effect give alice resistance infinite 1 true")
        first = watch.take(60)
        if block:
            server.setup("fill 0 -60 10 17 -52 10 stone")
        return [first, watch.take(140)]
    for kind in ("elder_guardian", "guardian"):
        for how in ({}, {"armor": True}, {"block": True}):
            context.case(f"beam {kind} {' '.join(how) or 'plain'}", lambda: beam(kind, **how))

    def thorns(kind, still):
        reset("8.5 -58 9.5")
        server.setup(f"summon {kind} 8.5 -58 6.5 {{PersistenceRequired:1b{',NoAI:1b' if still else ''}}}",
                     "item replace entity alice weapon.mainhand with diamond_sword")
        before = watch.take(20)
        server.setup(f"damage @e[type={kind},limit=1] 3 player_attack by alice")
        mid = watch.take(20)
        server.setup(f"damage @e[type={kind},limit=1] 3 magic by alice")
        return [before, mid, watch.take(20)]
    for kind in ("elder_guardian", "guardian"):
        for still in (True, False):
            context.case(f"thorns {kind} {'still' if still else 'free'}", lambda: thorns(kind, still))

    def death():
        reset()
        server.setup("summon elder_guardian 8.5 -57 8.5", "damage @e[type=elder_guardian,limit=1] 1000 player_attack by alice")
        return watch.take(40)
    context.case("death", death)
