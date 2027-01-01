# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718. Eight isolated hurt/death pairs per voice and goat type. Different sound keys select
a variant, differing pitch or volume a playback rule. For each health, twelve owned sitting wolves
call for 900 ticks. Bracket the last whine and first pant using actual health. A silent cohort
has no vote. Eight foxes by day and again by night test whether screeches have a separate clock.
"""
from probekit import field


def prepare(context):
    field.prepare(context, ("Pos", "Health", "sound_variant", "Sitting", "IsScreamingGoat"),
                  selectors=("@e[tag=subject,tag=!heard]",), extra=("tag @s add heard",), events=True)


def run(context):
    s = context.server
    bob = s.join("bob")
    s.setup("tick rate 500", "gamemode spectator bob", "tp bob 0.5 -58 0.5")
    owner = ",".join(map(str, field.data(s, "entity bob UUID")))
    variants = ("classic", "angry", "big", "cute", "grumpy", "puglin", "sad") if context.version.can("wolf_voices") else ("default",)

    def wound(kind, details):
        field.clear(s)
        s.setup(f'summon {kind} 2 -60 1 {{Tags:["subject"]{details}}}')
        return field.measure(context, 40, viewers=(bob,), subject=True, actions={
            2: ("damage @e[tag=subject,limit=1] 1 generic",), 16: ("damage @e[tag=subject,limit=1] 100 generic",)})

    for i in range(8):
        for voice in variants:
            extra = "" if voice == "default" else f',sound_variant:"minecraft:{voice}"'
            context.case(f"wolf {voice} {i}", lambda: wound("wolf", extra))
        for loud in (0, 1):
            context.case(f"goat screaming {loud} {i}", lambda: wound("goat", f",IsScreamingGoat:{loud}b"))

    def calls(kind, count, duration, day, details):
        field.clear(s)
        s.setup(f"time set {day}", *(f'summon {kind} {2 * (i % 4) - 3} -60 {2 * (i // 4) - 2} '
                                     f'{{Tags:["subject"]{details}}}' for i in range(count)))
        return field.measure(context, duration, viewers=(bob,), subject=True)

    for health in (2, 8, 9, 9.5, 10, 11, 12, 14, 16, 18, 19, 19.5, 20, 21, 30, 40):
        details = f',Owner:[I;{owner}],Sitting:1b,attributes:[{{id:"minecraft:max_health",base:40}}],Health:{health}f'
        context.case(f"tame at {health}", lambda: calls("wolf", 12, 900, 6000, details))
    for day in (6000, 18000):
        context.case(f"foxes at {day}", lambda: calls("fox", 8, 2400, day, ',attributes:[{id:"minecraft:movement_speed",base:0}]'))
