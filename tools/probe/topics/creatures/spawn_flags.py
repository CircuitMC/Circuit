# SPDX-License-Identifier: AGPL-3.0-only
"""Plain summons draw the same traits as natural spawns. Count the adults and babies that may
break doors and those that pick up loot, out of 320 of each kind, on a new and on an old world.
Seed 541. Compare shares, never single draws: at 10 percent, 32 of 320 have a deviation of 5.4.
"""
from probekit.scenes import Scene, entities

KINDS = ("zombie", "husk", "zombie_villager", "drowned", "zombified_piglin")


def run(context):
    server = context.server
    stage = Scene(context, "alice")
    stage.setup("gamemode spectator alice", "tp alice 8.5 -38 8.5 0 35")

    def count(kind):
        stage.setup("?kill @e[type=!player]")
        server.step(21)
        stage.setup("?kill @e[type=!player]")
        stage.setup(*[f"summon {kind} {i % 16}.5 -60 {i // 20}.5" for i in range(320)])
        rows = entities(server, f"@e[type={kind}]", "CanBreakDoors CanPickUpLoot IsBaby")
        tally = {}
        for row in rows:
            key = " ".join(k for k in ("IsBaby", "CanBreakDoors", "CanPickUpLoot") if row.get(k)) or "none"
            tally[key] = tally.get(key, 0) + 1
        return {"count": len(rows), "tally": tally}

    for age, time in (("new", 18000), ("old", 3618000)):
        for difficulty in ("easy", "normal", "hard"):
            stage.setup(f"difficulty {difficulty}", f"time set {time}")
            for kind in KINDS:
                context.case(f"{kind} {difficulty} {age}", lambda: count(kind))
