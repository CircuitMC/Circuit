# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718. Eight starts at each exact distance with an active player. A last sighting at
t=0 tests immediate despawn. Compare with bucket origin and a passenger, a fence leash and
unloading. Record hits before comparing idle lifetimes. A late spread of losses in the 3200-turn
cohorts is evidence for a clock and chance, a simultaneous loss at Peaceful for a difficulty gate.
"""
from probekit import field, journeys


def prepare(context):
    field.prepare(context, (*field.BODY, "PersistenceRequired", "FromBucket", "leash", "DeathTime"),
                  extra=("execute on vehicle run data modify storage field:tmp r.riding set from entity @s Pos",))


def run(context):
    s = context.server
    alice = s.join("alice")
    s.setup("tick rate 500", "?gamemode survival alice", "setblock 0 -56 0 glass", "tp alice 0.5 -55 0.5",
            "time set midnight", "effect give alice resistance infinite 4 true", "effect give alice saturation infinite 0 true",
            "fill 124 -59 -3 132 -53 3 glass hollow", "fill 125 -58 -2 131 -54 2 water",
            "setblock 129 -60 8 oak_fence")
    s.step(5)

    def aquatic(kind, distance, extra):
        s.setup("tp alice 0.5 -55 0.5")
        field.clear(s)
        s.setup(f'summon {kind} {distance}.5 -55 0.5 {{Tags:["subject"]{extra}}}')
        return {"player": field.data(s, "entity alice Pos"), **field.measure(context, 20, subject=True)}

    def far(treatment):
        field.clear(s)
        s.setup("tp alice 110.5 -60 8.5", 'summon cat 130.5 -60 8.5 {Tags:["subject"]}')
        if treatment == "leashed":
            s.setup("data merge entity @e[tag=subject,limit=1] {leash:[I;129,-60,8]}")
        if treatment == "mounted":
            s.setup("summon oak_boat 130.5 -60 8.5", "ride @e[tag=subject,limit=1] mount @e[type=oak_boat,limit=1]")
        before = field.measure(context, 5, subject=True)
        if treatment == "reload":
            journeys.unload(context, [(alice, "110.5 -60 8.5")], "130 -60 8")
        s.setup("tp alice 0.5 -60 8.5")
        return {"before": before, "after": field.measure(context, 100)}

    def idle(kind, hit):
        field.clear(s)
        s.setup("tp alice 0.5 -60 0.5", f'summon {kind} 60.5 -60 0.5 {{Tags:["subject"]}}')
        actions = {3200: ("difficulty peaceful",), 3210: ("difficulty normal",)}
        if hit:
            actions[550] = ("?damage @e[tag=subject,limit=1] 1 player_attack by alice",)
        return field.measure(context, 3220, actions=actions, subject=True)

    for i in range(8):
        for kind in ("cod", "squid", "dolphin", "axolotl"):
            for distance in (127, 128, 129):
                context.case(f"{kind} at {distance} run {i}", lambda: aquatic(kind, distance, ""))
        for kind in ("cod", "axolotl"):
            context.case(f"{kind} from bucket run {i}", lambda: aquatic(kind, 129, ",FromBucket:1b"))
        for treatment in ("free", "mounted", "leashed", "reload"):
            context.case(f"cat {treatment} run {i}", lambda: far(treatment))
        for kind in ("zombie", "parrot"):
            for hit in (True, False):
                context.case(f"idle {kind} hit {hit} run {i}", lambda: idle(kind, hit))
