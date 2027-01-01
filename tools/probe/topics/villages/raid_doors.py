# SPDX-License-Identifier: AGPL-3.0-only
"""Only interpret a lane when RaidId confirms the intended contrast. Compare a crossing,
an ordinary open, crack stages and destruction separately. An intact door and no approach
are not a refusal to break. Compare participant vs control at fixed difficulty and griefing,
then across rules. Seed 463, three raids per difficulty and griefing setting. The control
has CanJoinRaid off. Both see a living target before placement.
"""
from probekit import ProbeError
from probekit.corridor import STRONG, Watch, corridor, door
from probekit.raids import MEMBER, enter, remaining, village
from probekit.scenes import Scene, entity


def run(context):
    server = context.server
    stage = Scene(context, "alice", "bob")
    stage.setup("gamemode spectator bob", "tp bob 8.5 -38 8.5")

    def attempt(difficulty, grief):
        server.rules(mob_griefing=grief)
        village(stage, difficulty)
        left = remaining(enter(stage, 1))
        if not left:
            raise ProbeError("no omen")
        server.step(left + 310)
        wave = entity(server, "@e[type=pillager,limit=1]", MEMBER)
        if not wave or not wave.get("RaidId"):
            raise ProbeError("no live wave")
        subjects = {}
        for name, z, flag in (("raider", 4, 1), ("control", 12, 0)):
            corridor(server, z)
            subjects[name] = stage.summon("vindicator", 3.5, -40, z+.5, STRONG + f",CanJoinRaid:{flag}b")
        for _ in range(10):
            server.step(20)
            if (entity(server, subjects["raider"], MEMBER) or {}).get("RaidId"):
                break
        before = {k: entity(server, v, MEMBER) for k, v in subjects.items()}
        if not all(before.values()) or before["raider"].get("RaidId") != wave["RaidId"] or before["control"].get("RaidId"):
            raise ProbeError(f"no confirmed recruitment contrast: {before}")
        viewer = stage.players["bob"]
        viewer.rows()
        watch = Watch(context, viewer)
        for name, z in (("raider", 4), ("control", 12)):
            stage.setup(f"tp {subjects[name]} 3.5 -40 {z+.5}")
            stage.summon("villager", 14.5, -40, z+.5, STRONG + ",NoAI:1b")
        for tick in range(-8, 361):
            if tick == 0:
                for z in (4, 12):
                    door(server, z)
            server.step()
            watch.sample(tick, subjects)
        return {"before": before, "events": watch.events, "paths": watch.paths,
                "after": {k: entity(server, v, MEMBER) for k, v in subjects.items()}}

    for difficulty in ("easy", "normal", "hard"):
        for grief in (False, True):
            for i in range(3):
                context.case(f"{difficulty} griefing {grief} trial {i}", lambda: attempt(difficulty, grief))
