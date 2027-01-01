# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718. Sixteen swimmers per griefing setting and stack. Item disappearance together with a
hand change establishes pickup. Compare release delay, motion, thrower and persistence before and
after release. A remaining float beside an empty hand is a miss. Repeat with normal spawn rolls.
"""
from probekit import field


def prepare(context):
    field.prepare(context, (*field.BODY, "CanPickUpLoot", "PersistenceRequired", "Item", "PickupDelay",
                            "Thrower", "Age", *field.GEAR), selectors=("@e[type=dolphin]", "@e[type=item]"),
                  events=True, kinds=("dolphin", "item"))


def run(context):
    s = context.server
    bob = s.join("bob")
    s.setup("tick rate 500", "gamemode spectator bob", "tp bob 3 -55 3", "fill 0 -60 0 11 -56 11 glass",
            "fill 1 -59 1 10 -56 10 water")
    s.step(12)

    def swim(grief, item, i):
        field.clear(s)
        s.rules(mob_griefing=grief)
        extra = "" if i < 8 else " {CanPickUpLoot:1b}"
        s.setup("summon dolphin 5.5 -56 5.5" + extra, "tag @e[type=dolphin] add subject",
                f'summon item 6.5 -55.5 5.5 {{Tags:["float"],PickupDelay:0s,Item:{{id:"minecraft:{item}",count:1}}}}')
        return field.measure(context, 600, viewers=(bob,), subject=True)

    for grief in (True, False):
        for item in ("stick", "cod"):
            for i in range(16):
                context.case(f"grief {grief} {item} {i}", lambda: swim(grief, item, i))
