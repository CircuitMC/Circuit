# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 47, four fresh encounters per level, phase and roof. Use the built-in zombie profiles.

Compare the last normal mob UUIDs, equipment and registration with the first ominous ones.
Bad Omen left intact during cooldown implies a conversion gate. A replaced effect dates the
conversion and reveals its level scaling. Compare holder positions, stacks, launch packets and
spawn_item_after_ticks. A low roof suppressing holders differs from launching at reduced height.
"""
from probekit import ProbeError, encounter

CAGE = ('trial_spawner{normal_config:"minecraft:trial_chamber/melee/zombie/normal",'
        'ominous_config:"minecraft:trial_chamber/melee/zombie/ominous"}')


def prepare(context):
    potions = {context.version.name("entity", f"thrown_{kind}_potion").split(":")[-1] for kind in ("splash", "lingering")}
    encounter.prepare(context, "zombie item experience_orb ominous_item_spawner arrow wind_charge small_fireball "
                      + " ".join(sorted(potions)), blocks={"cage": "8 -60 8"},
                      checks={"ominous": "if block 8 -60 8 trial_spawner[ominous=true]",
                              "cooldown": "if block 8 -60 8 trial_spawner[trial_spawner_state=cooldown]"},
                      actions=["execute if data storage watch:log sweep run kill @e[type=zombie]"])


def run(context):
    server = context.server
    watch = encounter.Watch(context)
    server.setup("tp alice 8.5 -60 11.5", "gamemode spectator bob", "tp bob 10.5 -59 9.5",
                 "fill 0 -61 0 16 -51 16 stone hollow", "time set noon")
    server.rules(mob_spawning=True)

    def one(level, cooldown, low):
        watch.clear("?data remove storage watch:log sweep", "?effect clear alice", "?clear alice",
                    "?effect give alice resistance infinite 4 true", "tp alice 8.5 -60 11.5",
                    "?fill 1 -60 1 15 -52 15 air", "?fill 1 -61 1 15 -61 15 stone",
                    f"fill 1 {-57 if low else -52} 1 15 {-57 if low else -52} 15 stone",
                    f"setblock 8 -60 8 {CAGE}")
        result = {"normal": watch.take(100)}
        if not any(f.get("zombie") for f in result["normal"]["frames"]):
            raise ProbeError("no normal zombie wave")
        if cooldown:
            server.setup("data modify storage watch:log sweep set value 1b")
            result["finish"] = []
            for _ in range(4):
                result["finish"].append(watch.take(180))
                if result["finish"][-1]["frames"][-1]["cooldown"]:
                    break
            server.setup("data remove storage watch:log sweep")
            if not result["finish"][-1]["frames"][-1]["cooldown"]:
                raise ProbeError("did not reach cooldown")
        server.setup(f"item replace entity alice weapon.mainhand with ominous_bottle[ominous_bottle_amplifier={level-1}]")
        watch.players["alice"].use(180, 0)
        result["drink"] = watch.take(90)
        result["holders"] = [watch.take(200) for _ in range(3)]
        return result

    for level in (1, 5):
        for phase in ("active", "cooldown"):
            for roof in ("low", "high"):
                for n in range(4):
                    context.case(f"level {level} {phase} {roof} {n + 1}", lambda: one(level, phase == "cooldown", roof == "low"))
