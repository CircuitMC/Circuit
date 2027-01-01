# SPDX-License-Identifier: AGPL-3.0-only
"""Compare bed, bell and station approaches and the first SleepingX, last_slept and wake
ticks. Immediate forgetting on break implies block invalidation, a boundary-aligned loss
implies activity checks. Compare alice's ongoing view with bob joining during the night.
Seed 419, two complete days on newly populated halls, three of each timed break per age.
All three halls run together, 64 blocks apart. Day and game time are logged before movement.
"""
from probekit.merchants import resident
from probekit.scenes import Scene, bed, entity, hall, history, journal

HALLS = {"adult": (0, "farmer", "Xp:20"), "child": (64, "none", "Age:-60000"), "nitwit": (128, "nitwit", "Xp:0")}
KEYS = "Pos Brain SleepingX SleepingY SleepingZ VillagerData Inventory"


def prepare(context):
    journal(context, {name: (f"@e[tag={name},limit=1]", KEYS) for name in HALLS})


def run(context):
    server = context.server
    stage = Scene(context, "alice")
    stage.setup("gamemode spectator alice", "tp alice 4.5 -60 4.5")

    def begin(at):
        server.rules(daylight_cycle=False)
        stage.setup("?kill @e[type=!player]")
        server.step(21)
        stage.setup(f"time set {at}")
        for name, (x, job, more) in HALLS.items():
            hall(server, x)
            stage.setup(*bed(x+1, 1), f"setblock {x+10} -60 1 bell[attachment=floor]", f"setblock {x+6} -60 7 composter")
            stage.summon("villager", x+5.5, -60, 4.5, f'Tags:["{name}"],{more},' + resident(job))
        stage.take()

    def day():
        begin(0)
        server.rules(daylight_cycle=True)
        result = {"to night": history(server, 14000), "sleep": stage.take()}
        stage.seen["bob"] = []
        stage.players["bob"] = server.join("bob", want=("advancements",))
        try:
            stage.setup("gamemode spectator bob", "tp bob 5.5 -60 4.5")
            result["join"] = history(server, 20)
            result["joined view"] = stage.take()
            result["to dawn"] = history(server, 9950)
            stage.take()
            for _ in range(150):
                server.step()
                packets = stage.take()
                result.setdefault("waking", []).append([server.game_time(), entity(server, "@e[tag=adult,limit=1]", KEYS), packets])
            return result
        finally:
            stage.players.pop("bob").quit()

    def broken(what, at):
        begin(at-501)
        server.rules(daylight_cycle=True)
        server.step(500)
        before = {name: entity(server, f"@e[tag={name},limit=1]", KEYS) for name in HALLS}
        for x, _, _ in HALLS.values():
            stage.setup(f"setblock {x+1 if what == 'bed' else x+10} -60 1 air")
        return {"before": before, "after": history(server, 400)}

    for i in range(2):
        context.case(f"full day {i}", day)
    for i in range(3):
        for what in ("bed", "bell"):
            for at in (2000, 9000, 12000, 24000):
                context.case(f"{what} breaks at {at-1} trial {i}", lambda: broken(what, at))
