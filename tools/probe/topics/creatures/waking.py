# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718, eight hits per single infested block, source and griefing setting. The first changed
block and first new silverfish separate waking from replacement and its drop rule. Compare the
last in-range and first out-of-range offsets. Eight large slime deaths per turn test whether
splitting precedes removal or waits for reactivation. Record actual neighbor residency.
"""
from probekit import field, ProbeError

OFFSETS = ("10 -40 0", "11 -40 0", "0 -35 0", "0 -34 0")


def prepare(context):
    field.prepare(context, (*field.BODY, "DeathTime", "Size"), selectors=("@e[type=silverfish]", "@e[type=slime]"),
                  extra=("execute if loaded 656 -40 0 run data modify storage field:tmp r.east set value 1b",
                         *(f"execute if block {offset} infested_stone run data modify storage field:tmp r.infested set value 1b"
                           for offset in OFFSETS)))


def run(context):
    s = context.server
    s.join("alice")
    s.setup("tick rate 500", "gamemode creative alice", "time set midnight", "tp alice 0.5 -40 4.5",
            "fill -12 -41 -12 12 -41 12 stone")

    def alarm(offset, damage, grief):
        field.clear(s)
        s.rules(mob_griefing=grief)
        s.setup("?fill -12 -40 -1 12 -34 1 air", f"setblock {offset} infested_stone",
                'summon cow 0 -40 3 {NoAI:1b}', 'summon silverfish 0.5 -40 0.5 {Tags:["subject"],'
                'attributes:[{id:"minecraft:movement_speed",base:0},{id:"minecraft:knockback_resistance",base:1}]}')
        hit = f"damage @e[tag=subject,limit=1] 1 {damage}"
        log = field.measure(context, 42, actions={1: (hit,)}, subject=True)
        return {**log, "infested": field.passed(s, f"block {offset} infested_stone"),
                "stone": field.passed(s, f"block {offset} stone")}

    for grief in (True, False):
        for offset in OFFSETS:
            for damage in ("player_attack by alice", "mob_attack by @e[type=cow,limit=1]", "magic", "generic"):
                for i in range(8):
                    context.case(f"{offset} {damage} grief {grief} run {i}", lambda: alarm(offset, damage, grief))

    def split(when):
        s.setup("difficulty peaceful")
        s.step(25)
        s.setup("difficulty normal")
        s.load(640, 0, 655, 15)
        s.setup("?fill 640 -41 0 655 -41 15 stone", 'summon slime 655.5 -40 8.5 {Tags:["subject"],Size:3,NoAI:1b}')
        before = field.measure(context, when + 1, actions={1: ("damage @e[tag=subject,limit=1] 100 generic_kill",)},
                               subject=True)
        if when != 22:
            s.setup("forceload remove 640 0")
            for _ in range(60):
                s.step(20)
                if not field.passed(s, "loaded 640 -40 0"):
                    break
            else:
                raise ProbeError("slime column remained loaded")
            s.load(640, 0, 655, 15)
        return {"before": before, "return": field.measure(context, 40)}

    for tick in (19, 20, 22):
        for i in range(8):
            context.case(f"split {tick} run {i}", lambda: split(tick))
