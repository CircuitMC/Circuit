# SPDX-License-Identifier: AGPL-3.0-only
"""Compare the same UUID, wave, health and RaidId with the boss bar and saved totals.
An unchanged flag with reduced total, a restored total on return and an unconditional
rejoin are three different policies. The control stays at the same distance with its
ticket. The other wave members and village remain loaded throughout the absence.
Seed 461, four raids per treatment, two for the costlier restart. Only use absences
confirmed by both the chunk and entity tests. Record the actual duration across restart.
"""
from probekit import ProbeError
from probekit.raids import MEMBER, PACKETS, TYPES, enter, remaining, saved, village
from probekit.scenes import Scene, check, entities, entity, handle, restart


def run(context):
    server = context.server
    stage = Scene(context, "alice", packets=PACKETS)
    stage.setup("execute in the_nether run forceload add 0 0")
    server.step(10)
    stage.setup("execute in the_nether run fill 2 99 2 6 103 6 stone hollow")

    def trial(action):
        village(stage, "normal")
        left = remaining(enter(stage, 1))
        if not left:
            raise ProbeError("no raid omen")
        server.step(left + 310)
        before = entity(server, "@e[type=pillager,limit=1]", MEMBER)
        if not before or not before.get("RaidId"):
            raise ProbeError("no confirmed first wave pillager")
        who = handle(before["UUID"])
        stage.setup(*(f"?tp @e[type={kind}] 14.5 -60 12.5" for kind in TYPES),
                    f"tp {who} 72.5 -60 8.5", "tp alice -48.5 -60 8.5")
        stage.players["alice"].look(-90, 0)
        server.step(3)
        rows = []

        def observe():
            rows.append([server.game_time(), check(server, "loaded 72 -60 8"), entity(server, who, MEMBER), stage.take()])

        result = {"member": before, "before": saved(server), "ticks": rows}
        observe()
        if action == "dimension":
            stage.setup(f"execute as {who} in the_nether run tp @s 4.5 100 4.5")
        elif action != "control":
            stage.setup("forceload remove all", "forceload add -16 -16 31 31")
        try:
            if action in ("unload", "restart"):
                for _ in range(120):
                    server.step()
                    observe()
                    if not rows[-1][1] and rows[-1][2] is None:
                        break
                else:
                    raise ProbeError("pillager stayed loaded")
                result["unloaded"] = server.game_time()
            for _ in range(41):
                server.step()
                observe()
            result["during"] = saved(server)
            result["others"] = {kind: entities(server, f"@e[type={kind}]", MEMBER) for kind in TYPES}
            if action == "dimension":
                result["nether"] = entities(server, "@e[type=pillager,distance=0..]", MEMBER, "the_nether")
            if action == "restart":
                result["restart"] = restart(stage)
        finally:
            if action in ("unload", "restart"):
                server.load(*context.data["world"]["load"])
            if action == "dimension":
                stage.setup(f"execute in the_nether as {who} in overworld run tp @s 72.5 -60 8.5")
        for _ in range(60):
            server.step()
            observe()
        result["after"] = saved(server)
        stage.setup(f"?damage {who} 5 minecraft:player_attack by alice")
        server.step(3)
        observe()
        return result

    for action in ("control", "unload", "restart", "dimension"):
        for i in range(2 if action == "restart" else 4):
            context.case(f"{action} trial {i}", lambda: trial(action))
