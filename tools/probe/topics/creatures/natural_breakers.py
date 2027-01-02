# SPDX-License-Identifier: AGPL-3.0-only
"""No summon or data edit grants door breaking. Read the flag distribution before selecting
a naturally eligible adult. Compare its path, cracks, sounds, drops and the two halves by
player mode. No eligible adult is a censored sample, not evidence that a doorway resists.
Seed 509, Hard, desert night, at most 120 spawn batches and four trials per player mode.
Keep the observed species. The villager-free corridor presents just one possible player target.
"""
from probekit.corridor import Watch, corridor, door
from probekit.scenes import Scene, entities, entity, handle


def run(context):
    server = context.server
    stage = Scene(context, "alice", "bob")
    stage.setup("difficulty hard", "time set 3618000", "gamemode spectator bob", "tp bob 8.5 -39 11.5")
    server.step(10)

    def sample(mode):
        stage.setup("gamemode creative alice", "tp alice 8.5 -60 8.5", "?effect give alice resistance infinite 4 true")
        stage.players["alice"].look(0, 0)
        batches = []
        for _ in range(10):
            stage.setup("?kill @e[type=!player]")
            server.step(21)
            server.rules(mob_spawning=True)
            server.step(120)
            server.rules(mob_spawning=False)
            counts, candidate = {}, None
            for kind in ("zombie", "husk"):
                group = entities(server, f"@e[type={kind}]", "UUID CanBreakDoors IsBaby Pos equipment ArmorItems")
                breakers = [e for e in group if e.get("CanBreakDoors") and not e.get("IsBaby")]
                counts[kind] = [len(group), len(breakers)]
                if breakers and candidate is None:
                    candidate = kind, breakers[0]
            batches.append(counts)
            if candidate:
                break
        else:
            return {"batches": batches, "eligible": False}
        kind, chosen = candidate
        who = handle(chosen["UUID"])
        corridor(server, 8)
        stage.setup(f"tag {who} add chosen", "?kill @e[type=!player,tag=!chosen]",
                    f"tp {who} 3.5 -40 8.5", "tp alice 14.5 -40 8.5", f"gamemode {mode} alice")
        viewer = stage.players["bob"]
        viewer.rows()
        watch = Watch(context, viewer)
        for tick in range(-8, 361):
            if tick == 0:
                door(server, 8)
            server.step()
            watch.sample(tick, {"walker": who, "alice": "alice"})
        return {"batches": batches, "kind": kind, "chosen": chosen, "paths": watch.paths, "events": watch.events,
                "left": entity(server, who, "Pos Health CanBreakDoors"), "drops": entities(server, "@e[type=item,x=8,y=-40,z=8,distance=..5]", "Item Pos")}

    for i in range(4):
        for mode in ("survival", "creative", "spectator"):
            context.case(f"{mode} trial {i}", lambda: sample(mode))
