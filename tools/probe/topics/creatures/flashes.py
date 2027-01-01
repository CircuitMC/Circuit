# SPDX-License-Identifier: AGPL-3.0-only
"""Compare sequential strikes by separate bolts with multiple flashes of one bolt. Re-aim the second
bolt at the surviving animal or witch. Each frame includes whether that bolt still exists and what happened to color, leash, tags,
riding and sleep. If a witch vanishes on Peaceful, the two viewers can distinguish its
brief spawn from no conversion. A sleeping or mounted control must have reached that state.
Seed 491, twelve fresh subjects of each kind per difficulty, two summoned bolts per subject.
"""
from probekit import ProbeError
from probekit.merchants import resident
from probekit.scenes import Scene, bed, check, entity, value

KEYS = "UUID Tags Pos Type variant Health Fire leash Brain SleepingX SleepingY SleepingZ Passengers"


def run(context):
    server = context.server
    stage = Scene(context, "alice", "bob")
    stage.setup("time set midnight")

    def trial(mode, subject):
        stage.clear((.5, .5), (2.5, .5))
        stage.setup(f"?difficulty {mode}", "gamemode spectator alice", "gamemode spectator bob")
        animal = subject in ("red", "brown")
        if subject == "sleeping":
            stage.setup(*bed(3, 3))
        data = ('Tags:["marked"],attributes:[{id:"minecraft:max_health",base:100}],Health:100f,' +
                (f'Type:"{subject}"' if animal else resident("farmer")))
        who = stage.summon("mooshroom" if animal else "villager", 3.5, -60, 2.5, data)
        if subject == "mounted":
            vehicle = stage.summon("minecart", 3.5, -60, 2.5)
            stage.setup(f"ride {who} mount {vehicle}")
        if subject == "sleeping":
            for _ in range(60):
                server.step(10)
                if check(server, f"data entity {who} SleepingX"):
                    break
            else:
                raise ProbeError("villager did not sleep")
        server.step(2)
        stage.take()
        log, bolts = [], []
        for tick in range(51):
            if tick in (1, 26):
                pos = value(server.ask(f"data get entity {who} Pos"))
                if not pos and not animal:
                    pos = value(server.ask("data get entity @e[type=witch,limit=1] Pos"))
                if not pos and not bolts:
                    raise ProbeError("missing subject before first strike")
                bolts.append(pos or bolts[0])
                spot = " ".join(f"{v:.4f}" for v in bolts[-1])
                stage.setup(f"summon lightning_bolt {spot}")
            server.step()
            live = {kind: entity(server, f"@e[type={kind},limit=1]", KEYS) for kind in
                    (("mooshroom",) if animal else ("villager", "witch", "minecart"))}
            log.append([tick, check(server, "entity @e[type=lightning_bolt]"), live, stage.take()])
        return {"strikes": bolts, "ticks": log}

    for mode in ("normal", "peaceful"):
        for subject in ("red", "brown", "standing", "sleeping", "mounted"):
            for i in range(12):
                context.case(f"{mode} {subject} trial {i}", lambda: trial(mode, subject))
