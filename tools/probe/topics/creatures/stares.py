# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718. Sixteen starts per gaze duration and eight long waits per light and held state.
The first angry target after looking away brackets acquisition. A jump in position across x=16
with little prior velocity is a teleport. Compare sun with shade and the first carried-state
transition with griefing on and off. No transition in a short wait only bounds the rate.
"""
from probekit import field


def prepare(context):
    field.prepare(context, (*field.BODY, "Rotation", "AngerTime", "AngryAt", "carriedBlockState"),
                  selectors=("@e[tag=subject]", "alice"), events=True, targets=True,
                  extra=("execute if loaded 16 -60 0 run data modify storage field:tmp r.east set value 1b",))


def run(context):
    s = context.server
    s.join("alice")
    bob = s.join("bob")
    s.setup("tick rate 1000", "gamemode spectator bob", "tp bob 15 -57 5", "tag alice add player",
            "effect give alice resistance infinite 4 true", "effect give alice saturation infinite 0 true")

    def one(look, time=18000, shade=False, held=False, grief=True):
        field.clear(s)
        s.rules(mob_griefing=grief)
        s.setup(f"time set {time}", "tp alice 7.5 -60 0.5 90 0", "?fill 8 -60 -6 23 -56 6 air",
                "?fill 8 -61 -6 23 -61 6 dirt", "?setblock 16 -60 1 dirt")
        if shade:
            s.setup("fill 8 -56 -6 23 -56 6 stone")
        extra = ',carriedBlockState:{Name:"minecraft:dirt"}' if held else ""
        s.setup(f'summon enderman 15.5 -60 0.5 {{Tags:["subject"],PersistenceRequired:1b{extra}}}')
        actions = {}
        if look:
            actions = {0: ("rotate alice facing entity @e[tag=subject,limit=1] eyes",), look: ("rotate alice 90 0",)}
        return field.measure(context, 120 if look else 1600, actions=actions, viewers=(bob,), subject=True)

    for look in (1, 4, 5, 6, 20):
        for i in range(16):
            context.case(f"look {look} run {i}", lambda: one(look))
    for time, shade in ((6000, False), (6000, True), (18000, False)):
        for held in (True, False):
            for grief in (True, False):
                for i in range(8):
                    context.case(f"{time} shade {shade} held {held} grief {grief} run {i}",
                                 lambda: one(0, time, shade, held, grief))
