# SPDX-License-Identifier: AGPL-3.0-only
"""Compare the exact starting position and remembered meeting point with the route after
powering a bell. The near control checks that the setup really rings. A sharp distance cutoff
is hearing range, a wall effect tests sight, and a walk to an unclaimed bell's warning rules
out a remembered-bell requirement. Watch when work resumes even with a blocked or absent bed.
Seed 409, three farmers per distance, placement time and geometry. Early bells give a chance
to claim the site. Check the actual meeting_point memory before counting a claim. Late
bells are installed in the same frozen tick as the strike. Repeated positions are omitted.
"""
from probekit.merchants import resident
from probekit.scenes import Scene, bed, entity, hall, history, journal

KEYS = "Pos Brain SleepingX"


def prepare(context):
    journal(context, {"farmer": ("@e[type=villager,limit=1]", KEYS)})


def run(context):
    server = context.server
    stage = Scene(context, "alice")
    stage.setup("time set 3000", "gamemode spectator alice")

    def ring(distance, scenario, early):
        stage.setup("?kill @e[type=!player]")
        server.step(21)
        hall(server, width=42)
        bell = 3 + distance
        put = f"setblock {bell} -60 4 bell[attachment=floor]"
        stage.setup(f"tp alice {bell+.5} -60 6.5", "setblock 3 -60 1 composter")
        if scenario != "missing":
            stage.setup(*bed(3, 8))
        if early:
            stage.setup(put)
        who = stage.summon("villager", 3.5, -60, 4.5, "Xp:10," + resident("farmer"))
        server.step(500)
        if scenario == "wall":
            stage.setup("fill 7 -60 0 7 -58 9 stone")
        elif scenario == "blocked":
            stage.setup("fill 0 -60 6 41 -58 6 stone")
        if not early:
            stage.setup(put)
        stage.setup(f"tp {who} 3.5 -60 4.5")
        before = entity(server, who, KEYS)
        stage.take()
        stage.setup(f"setblock {bell+1} -60 4 redstone_block")
        route = history(server, 800)
        return {"before": before, "route": route, "heard": stage.take()}

    for i in range(3):
        for distance in (8, 31, 32, 33):
            for early in (True, False):
                for scenario in ("open", "wall", "blocked", "missing"):
                    context.case(f"early {early} {scenario} at {distance} trial {i}", lambda: ring(distance, scenario, early))
