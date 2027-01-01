# SPDX-License-Identifier: AGPL-3.0-only
"""Use a golem actually called by rested villagers. Compare AngryAt and AngerTime with the
live target and each player's health. A missing target with a retained timer is a search,
a lost timer is forgiveness. Retargeting bob without a second blow tests universal anger.
Seed 433, three fresh golems per combination of rules and interruption.
"""
from probekit.merchants import resident
from probekit.scenes import Scene, check, handle, history, journal, value


def prepare(context):
    journal(context, {"guardian": ("@e[type=iron_golem,limit=1]", "UUID AngryAt AngerTime Pos Health"),
                      "alice": ("alice", "Health"), "bob": ("bob", "Health")},
            ["execute as @e[type=iron_golem,limit=1] on target run data modify storage scene:now state.target set from entity @s UUID"])


def run(context):
    server = context.server
    stage = Scene(context, "alice", "bob")
    stage.players["alice"].request(op="respawn", value=True)
    stage.setup("time set 10000", "spawnpoint alice 8 -60 7")
    server.step(50)

    def provoke(forgive, universal, action):
        stage.clear((8.5, 7.5), (12.5, 8.5), radius=14)
        server.rules(forgive_dead_players=forgive, universal_anger=universal)
        stage.setup("fill 2 -60 2 6 -60 5 oak_fence", "fill 3 -60 3 5 -60 4 air")
        slept = server.game_time()-20
        for i in range(5):
            stage.summon("villager", 3.5+i%3, -60, 3.5+i//3,
                         f'Brain:{{memories:{{"minecraft:last_slept":{{value:{slept}L}}}}}},' + resident("nitwit"))
        for _ in range(36):
            server.step(100)
            if check(server, "entity @e[type=iron_golem]"):
                break
        else:
            return {"called": False}
        stage.setup("tp @e[type=iron_golem,limit=1] 8.5 -60 9.5")
        server.step(2)
        who = handle(value(server.ask("data get entity @e[type=iron_golem,limit=1] UUID")))
        stage.attack("alice", who)
        result = {"players": [stage.uuid(name) for name in stage.players], "hit": history(server, 20)}
        if action == "wall":
            stage.setup("fill 19 -60 5 23 -57 9 stone hollow", "tp alice 21.5 -60 7.5")
        elif action == "far":
            stage.setup("tp alice 100.5 -60 7.5")
        else:
            stage.setup("kill alice")
        result["away"] = history(server, 100)
        stage.setup("tp alice 8.5 -60 7.5", "?effect give alice resistance infinite 4 true")
        result["back"] = history(server, 700)
        return result

    for forgive in (False, True):
        for universal in (False, True):
            for action in ("wall", "far", "death"):
                for i in range(3):
                    context.case(f"forgive {forgive} universal {universal} {action} trial {i}",
                                 lambda: provoke(forgive, universal, action))
