# SPDX-License-Identifier: AGPL-3.0-only
"""Read the claimed home, effects, stored origin and both clients. If entry leaves Bad Omen
intact, conversion was gated. Losing Raid Omen without a wave is a distinct cancellation.
Compare the saved raid and live wave with the old origin, the destination and the level.
Check the actual dimension and milk remainder. A failed crossing is no test of portal policy.
Seed 449, two independent entries per level and treatment, including controls at entry
and at expiry. The portal delay is set to one tick.
"""
from probekit.raids import MEMBER, PACKETS, effects, enter, remaining, saved, village
from probekit.scenes import Scene, entities, history, journal, player_slots


def prepare(context):
    journal(context, {"player": ("alice", "Dimension raid_omen_position active_effects Health"),
                      "first": ("@e[type=pillager,limit=1]", "UUID Wave RaidId")})


def run(context):
    server = context.server
    stage = Scene(context, "alice", "bob", packets=PACKETS)
    alice = stage.players["alice"]
    alice.request(op="respawn", value=True)
    stage.setup("gamemode spectator bob", "tp bob 12.5 -58 10.5", "spawnpoint alice 13 -60 8",
                "execute in the_nether run forceload add 0 0")
    server.step(20)
    for prefix, x, y in (("", 20, -60), ("execute in the_nether run ", 2, 100)):
        stage.setup(f"{prefix}fill {x-1} {y-1} 7 {x+2} {y+3} 7 obsidian",
                    f"{prefix}fill {x} {y} 7 {x+1} {y+2} 7 nether_portal[axis=x]")

    def trial(level, action):
        result = {"home": village(stage, "normal")}
        stage.setup("?clear alice")
        if action == "disabled on entry":
            server.rules(disable_raids=True)
        elif action == "peaceful on entry":
            stage.setup("difficulty peaceful")
        elif action == "spectating on entry":
            stage.setup("gamemode spectator alice")
        result["entry"] = enter(stage, level)
        left = remaining(result["entry"])
        lead = 40 if action == "milk" else 6 if action == "portal" else 2
        if left is not None and left > lead:
            server.step(left - lead)
        result["before"] = effects(server)
        if action == "milk":
            stage.hold("alice", "milk_bucket")
            alice.use(0, 0)
            stage.read()
        elif action == "portal":
            stage.setup("tp alice 20.5 -60 7.5")
        elif action == "death":
            stage.setup("kill alice")
        elif action == "spectator":
            stage.setup("gamemode spectator alice")
        elif action == "peaceful":
            stage.setup("difficulty peaceful")
        elif action == "disabled":
            server.rules(disable_raids=True)
        result["expiry"] = history(server, lead + 20)
        result["after"] = effects(server)
        result["slots"] = player_slots(server)
        result["raid"] = saved(server)
        result["view"] = stage.take()
        server.step(330)
        result["wave"] = entities(server, "@e[type=pillager]", MEMBER)
        result["later"] = stage.take()
        return result

    for level in (1, 5):
        for action in ("control", "milk", "death", "spectator", "peaceful", "disabled", "portal",
                       "disabled on entry", "peaceful on entry", "spectating on entry"):
            for i in range(2):
                context.case(f"level {level} {action} trial {i}", lambda: trial(level, action))
