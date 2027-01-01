# SPDX-License-Identifier: AGPL-3.0-only
"""Hard, griefing enabled. Watch a zombie (z=2) and a husk (z=14) in parallel.
Compare refusal to pursue with failure at the leaf. A new stage zero or a full new delay
means progress was lost. Finishing after just the balance supports continuation. Check
the old and new entity ids, the reset packet and drops independently. The observer cannot
see an unloaded door. A missing crack is a negative trial, never a completed interruption.
Seed 359, four runs per player mode and two per interruption. The interruption starts
40 ticks after the first visible crack in either lane. Startup ticks are reported separately.
"""
from probekit.corridor import STRONG, Watch, corridor, door
from probekit.scenes import entities, restart, unload
from probekit.stage import Stage


def run(context):
    server = context.server
    stage = Stage(context, "alice", "bob", "eve")
    stage.setup("tick rate 1000", "difficulty hard", "time set midnight", "gamemode spectator eve",
                "execute in the_nether run forceload add 0 0")
    server.step(20)
    stage.setup("execute in the_nether run fill 1 99 1 4 103 14 stone",
                "execute in the_nether run fill 2 100 2 3 102 13 air")

    def viewers(mode):
        for name, z in (("alice", 2), ("bob", 14)):
            stage.setup(f"gamemode {mode} {name}", f"effect give {name} resistance infinite 4 true",
                        f"tp {name} 14.5 -40 {z+.5} 90 0")
        stage.setup("tp eve 8.5 -39 8.5 0 0")
        server.step(2)
        for client in stage.players.values():
            client.look(90, 0)

    def trial(mode, action=None):
        stage.setup("?kill @e[type=!player]")
        server.step(21)
        stage.setup("?kill @e[type=!player]")
        for z in (2, 14):
            corridor(server, z)
        viewers(mode)
        viewer = stage.players["eve"]
        viewer.rows()
        watch = Watch(context, viewer)
        subjects = {kind: stage.summon(kind, 3.5, -40, z+.5, STRONG + ",CanBreakDoors:1b,CanPickUpLoot:0b")
                    for kind, z in (("zombie", 2), ("husk", 14))}
        subjects.update(alice="alice", bob="bob")
        due, interruption = None, None
        for tick in range(-8, 401):
            if tick == 0:
                for z in (2, 14):
                    door(server, z)
            server.step()
            cracks = watch.sample(tick, subjects)
            if action and cracks and due is None:
                due = tick + 40
            if tick != due:
                continue
            interruption = [action, tick, server.game_time()]
            if action == "replace":
                for z in (2, 14):
                    stage.setup(f"setblock 8 -40 {z} air")
                    door(server, z, "copper")
            elif action == "column":
                interruption.append(unload(stage, 8, 8, [subjects["zombie"], subjects["husk"]], lambda: server.step(30)))
                viewers(mode)
            elif action == "restart":
                interruption.append(restart(stage))
                watch.viewer = stage.players["eve"]
            elif action == "dimension":
                for i, kind in enumerate(("zombie", "husk")):
                    stage.setup(f"execute as {subjects[kind]} in the_nether run tp @s 2.5 100 {2+i*10}.5")
                server.step(30)
                for kind, z in (("zombie", 2), ("husk", 14)):
                    stage.setup(f"execute in the_nether as {subjects[kind]} in overworld run tp @s 7.5 -40 {z+.5}")
            interruption.append(server.game_time())
        return {"paths": watch.paths, "events": watch.events, "interruption": interruption,
                "drops": entities(server, "@e[type=item]", "Item Pos")}

    for mode in ("survival", "creative", "spectator"):
        for n in range(4):
            context.case(f"{mode} trial {n}", lambda: trial(mode))
    for action in ("replace", "column", "dimension", "restart"):
        for n in range(2):
            context.case(f"survival then {action} trial {n}", lambda: trial("survival", action))
