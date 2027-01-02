# SPDX-License-Identifier: AGPL-3.0-only
"""Which members of a raid open the closed door of the village house, and when it is shut again.
Each kind comes alone from the west through a covered corridor that ends at the door, once it
carries the id of the raid. Only a path that reaches the door says something about it. Two
villagers live behind it. One pillager of the first wave is kept apart without a mind, so
that the raid goes on. Seed 467, three raids, each kind also with a copper door.
"""
from probekit import ProbeError
from probekit.corridor import STRONG, Watch
from probekit.raids import MEMBER, TYPES, enter, remaining, village
from probekit.scenes import Scene, entity, handle

KINDS = ("vindicator", "pillager", "evoker", "illusioner", "witch")
DOOR = 5


def close(stage, material):
    stage.setup(*(f"?setblock {DOOR} {y} 8 air" for y in (-60, -59)),
                *(f"setblock {DOOR} {y} 8 {material}_door[half={half},facing=east,hinge=left]"
                  for y, half in ((-60, "lower"), (-59, "upper"))))


def run(context):
    server = context.server
    stage = Scene(context, "alice", "bob")
    stage.setup("gamemode spectator bob", "tp bob 5.5 -56 8.5")

    def raid(trial):
        village(stage, "normal")
        left = remaining(enter(stage, 1))
        if not left:
            raise ProbeError("no omen")
        stage.setup("?fill -13 -60 7 4 -57 9 stone", "fill -12 -60 8 4 -59 8 air", "gamemode creative alice")
        close(stage, "oak")
        server.step(left + 310)
        wave = entity(server, "@e[type=pillager,limit=1]", MEMBER)
        if not wave or not wave.get("RaidId"):
            raise ProbeError("no live wave")
        stage.setup(f"tag {handle(wave['UUID'])} add kept", "data merge entity @e[tag=kept,limit=1] {NoAI:1b,Invulnerable:1b}",
                    "tp @e[tag=kept] 30.5 -60 30.5", *(f"?kill @e[type={kind},tag=!kept]" for kind in TYPES))
        result = {}
        for material in ("oak", "copper"):
            for kind in KINDS:
                close(stage, material)
                who = stage.summon(kind, -10.5, -60, 8.5, STRONG + ",CanJoinRaid:1b")
                for _ in range(10):
                    server.step(20)
                    if (entity(server, who, MEMBER) or {}).get("RaidId"):
                        break
                close(stage, material)
                stage.setup(f"tp {who} -10.5 -60 8.5")
                viewer = stage.players["bob"]
                viewer.rows()
                watch = Watch(context, viewer, x=DOOR, y=-60)
                member = entity(server, who, MEMBER)
                for tick in range(300):
                    server.step()
                    watch.sample(tick, {kind: who})
                result[f"{material} {kind}"] = {"member": member, "events": watch.events, "path": watch.paths[kind]}
                stage.setup(f"kill {who}", "?kill @e[type=vex]")
                server.step(25)
        return result

    for trial in range(3):
        context.case(f"raid {trial}", lambda: raid(trial))
