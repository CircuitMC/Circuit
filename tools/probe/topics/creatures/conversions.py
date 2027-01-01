# SPDX-License-Identifier: AGPL-3.0-only
"""Contrast feet-only and eye immersion with drained and uninterrupted cells. A retained
countdown on drying implies commitment. Compare the observed last source tick, first new
UUID, equipment and status under continuous exposure, unload and dimension travel. For
Nether creatures the clock starts at 295, inspect before and after ticks 299 and 300.
If immunity changes the clock it is distinct from suppressing conversion alone. Seed 487,
four subjects per kind and treatment. Portal trials include a physical return portal,
recording the dimension via the actual position and portal cooldown. For unload, check
which species actually left. Conversion before departure does not test persistence of the timer.
"""
from probekit.scenes import Scene, entities, entity, hall, history, journal, leave, unload

KINDS = ("husk", "zombie", "drowned", "piglin", "piglin_brute", "hoglin", "zoglin", "zombified_piglin")
KEYS = ("UUID Pos Tags InWaterTime DrownedConversionTime TimeInOverworld IsImmuneToZombification "
        "PortalCooldown ArmorItems HandItems equipment active_effects IsBaby Health")


def prepare(context):
    journal(context, {k: (f"@e[type={k},limit=1]", KEYS) for k in KINDS})


def run(context):
    server = context.server
    stage = Scene(context, "alice")
    stage.setup("time set midnight", "gamemode spectator alice", "tp alice 6.5 -60 6.5",
                "execute in the_nether run forceload add 0 0")
    server.step(20)
    stage.setup("execute in the_nether run fill 0 98 0 12 107 12 stone hollow",
                "execute in the_nether run fill 6 99 6 9 103 6 obsidian",
                "execute in the_nether run fill 7 100 6 8 102 6 nether_portal[axis=x]",
                "fill 54 -61 48 57 -57 48 obsidian", "fill 55 -60 48 56 -58 48 nether_portal[axis=x]")

    def trial(kind, action):
        wet = kind in ("husk", "zombie")
        stage.setup("?kill @e[type=!player]", "?execute in the_nether run kill @e[type=!player,distance=0..]")
        server.step(21)
        hall(server)
        stage.setup("tp alice 6.5 -60 6.5")
        if wet:
            stage.setup("fill 1 -60 1 3 -58 3 stone", "fill 2 -60 2 2 -58 2 air", "setblock 2 -60 2 water")
            if action != "feet":
                stage.setup("setblock 2 -59 2 water")
        if action == "unload":
            leave(stage)
            server.step(100)
        extra = "NoGravity:1b" if wet else f"TimeInOverworld:295,IsImmuneToZombification:{int(action == 'immune')}b"
        who = stage.summon(kind, 2.5, -60, 2.5, 'Tags:["subject"],PersistenceRequired:1b,' + extra)
        if kind != "hoglin":
            stage.setup(f"item replace entity {who} armor.head with iron_helmet",
                        f"item replace entity {who} weapon.mainhand with iron_sword")
        stage.take()
        result = {"begin": entity(server, who, KEYS)}
        if wet:
            server.step(590)
        result["lead"] = history(server, (9 if action != "committed" else 20) if wet else 4)
        result["before"] = entity(server, who, KEYS)
        if action in ("dry", "committed"):
            stage.setup("fill 2 -60 2 2 -58 2 air")
        elif action == "unload":
            # Either the subject or its replacement may be the body that actually leaves.
            witness = "@e[type=!player,type=!item,type=!experience_orb,distance=0..]"
            result["leaving"] = []
            result["absent"] = unload(stage, 2, 2, [witness], lambda: server.step(60),
                                      parked=True, departure=result["leaving"])
            stage.setup("tp alice 6.5 -60 6.5")
        elif action in ("dimension", "portal"):
            stage.setup(f"execute as {who} in the_nether run tp @s 3.5 100 3.5")
            result["nether"] = history(server, 10)
            if action == "portal":
                stage.setup(f"execute in the_nether run tp {who} 7.5 100 6.5")
            else:
                stage.setup(f"execute in the_nether as {who} in overworld run tp @s 2.5 -60 2.5")
        result["after"] = history(server, 340 if wet else 40)
        result["view"] = stage.take()
        if action in ("portal", "dimension"):
            result["still in nether"] = entities(server, "@e[type=!player,distance=0..]", KEYS, "the_nether")
        result["remaining"] = entities(server, "@e[type=!player,type=!item,type=!experience_orb,distance=0..]", KEYS)
        return result

    for kind in ("zombie", "husk", "piglin", "piglin_brute", "hoglin"):
        specific = ("feet", "dry", "committed") if kind in ("husk", "zombie") else ("immune", "portal")
        for action in ("control", "unload", "dimension", *specific):
            for i in range(4):
                context.case(f"{kind} {action} trial {i}", lambda: trial(kind, action))
