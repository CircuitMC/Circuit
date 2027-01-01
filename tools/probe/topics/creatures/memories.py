# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718. Eight trials per species and break. While the bee's own column stays active, let
only its flower or hive leave, then compare both coordinates. Compare a dancing allay beside a
playing jukebox and a llama's actual retaliation with unbroken, reloaded and dimension courses.
Lost state on return points to serialization, loss only on transfer to a world-specific memory.
A spit already released by the break is a timing miss. Confirm dancing from the metadata.
"""
from probekit import field, journeys


def prepare(context):
    field.prepare(context, (*field.BODY, "Brain", "hive_pos", "flower_pos", "HasNectar", "DuplicationCooldown",
                            "CanDuplicate", "PortalCooldown", "Item"), selectors=("@e[tag=subject]", "@e[type=llama_spit]"),
                  events=True, targets=True, kinds=("bee", "allay", "llama", "llama_spit"),
                  extra=("execute if dimension minecraft:the_nether run data modify storage field:tmp r.nether set value 1b",
                         "execute if loaded 64 -60 0 run data modify storage field:tmp r.hiveLoaded set value 1b",
                         "execute if loaded -63 -60 0 run data modify storage field:tmp r.flowerLoaded set value 1b"))


def run(context):
    s = context.server
    alice = s.join("alice")
    bob = s.join("bob")
    s.setup("tick rate 500", "gamemode survival alice", "gamemode spectator bob", "time set noon",
            "effect give alice resistance infinite 4 true", "tag alice add player",
            "setblock 64 -60 0 beehive", "setblock -63 -61 0 grass_block", "setblock -63 -60 0 poppy")
    journeys.portal(s)
    places = [(alice, "1.5 -60 4.5"), (bob, "4.5 -58 5.5")]

    def scene(kind, interruption):
        field.clear(s)
        s.setup("tp alice 1.5 -60 4.5", "tp bob 4.5 -58 5.5", "?setblock 2 -60 3 air", "?clear alice")
        details = {"bee": ",hive_pos:[I;64,-60,0],flower_pos:[I;-63,-60,0]",
                   "allay": ",DuplicationCooldown:1200L", "llama": ""}[kind]
        s.setup(f'summon {kind} 6.5 -60 4.5 {{Tags:["subject"],PersistenceRequired:1b{details}}}')
        actions = {}
        if kind == "allay":
            s.setup("setblock 2 -60 3 jukebox", "item replace entity alice weapon.mainhand with music_disc_cat")

            def play():
                alice.use_on(2, -60, 3)
                alice.request(op="settle")
            actions[1] = play
        if kind == "llama":
            actions[1] = ("damage @e[tag=subject,limit=1] 1 player_attack by alice",)
        initial = field.measure(context, 20 if kind == "llama" else 60, viewers=(bob,), actions=actions, subject=True)
        result = {"initial": initial}
        if kind == "allay":
            result["playing"] = field.passed(s, "block 2 -60 3 jukebox[has_record=true]")
        if interruption in ("hive", "flower"):
            missing, retained = (64, -63) if interruption == "hive" else (-63, 64)
            result["leaving"] = journeys.unload(context, places, f"{missing} -60 0",
                                                 ("forceload add 0 0", f"forceload add {retained} 0"))
        elif interruption == "unload":
            result["leaving"] = journeys.unload(context, places)
        elif interruption == "dimension":
            s.setup("execute in minecraft:the_nether run tp @e[tag=subject] 1.5 65 3.5",
                    "execute in minecraft:the_nether run tp bob 3 67 3")
        result["break"] = field.packets(context, bob.rows())
        result["after"] = field.measure(context, 160, viewers=(bob,))
        if interruption == "dimension":
            result["crossed"] = journeys.crossed(result["after"])
            s.setup("execute in minecraft:overworld run tp bob 4.5 -58 5.5",
                    "?execute in minecraft:overworld run tp @e[tag=subject] 6.5 -60 4.5")
            result["home"] = field.measure(context, 80, viewers=(bob,))
        return result

    for kind in ("bee", "allay", "llama"):
        for interruption in ("none", "unload", "dimension") + (("hive", "flower") if kind == "bee" else ()):
            for i in range(8):
                context.case(f"{kind} {interruption} run {i}", lambda: scene(kind, interruption))
