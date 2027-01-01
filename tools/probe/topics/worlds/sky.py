# SPDX-License-Identifier: AGPL-3.0-only
"""A ramp resumed part way through after login or restart needs the previous level. A ramp
from zero needs only the saved flags. Compare timer deltas with elapsed game time. Eight
game-chosen storms on world seed zero sample duration ranges. The two command draws
bracketing each storm are observable samples. They cannot identify internal random state.
The natural trial stops short of the saved transition, then steps across it. A time budget
or absent timer is a limit on the observation, never evidence that rain cannot start.
"""
from probekit import nbt
from probekit.views import View, check

KEEP = {"game_state_change", "update_time", "respawn", "position"}


def timers(server):
    server.ask("save-all flush")
    path = server.world / "level.dat"
    if not path.is_file():
        return {}
    level = nbt.read(path)["Data"]
    return {k: level[k] for k in ("Time", "rainTime", "thunderTime", "clearWeatherTime", "raining", "thundering") if k in level}


def run(context):
    server, view = context.server, View(context)

    def enter():
        client = server.join("alice", want=["update_time"])
        server.setup("tick rate 200", "gamemode creative alice")
        return client

    def follow(ticks):
        events = []
        for t in range(ticks + 1):
            if t:
                server.step()
            if rows := view.read(client, KEEP):
                events.append([t, rows])
        return {"events": events, "saved": timers(server), **check(server, "time query gametime",
                'execute if predicate {condition:"minecraft:weather_check",raining:true}',
                'execute if predicate {condition:"minecraft:weather_check",thundering:true}')}

    client = enter()
    server.setup("weather clear 10s")
    server.step(120)
    client.rows()
    server.setup("weather thunder 60s")
    context.case("onset", lambda: follow(45))
    for level, y in (("the_nether", 150), ("overworld", -60)):
        server.setup(f"execute in {level} run tp alice 0.5 {y} 0.5")
        context.case(level, lambda: follow(5))
    server.stop()
    server.start()
    server.freeze()
    client = enter()
    context.case("after restart", lambda: follow(105))
    server.setup("weather clear 10s")
    context.case("clearing", lambda: follow(105))

    def duration():
        before = server.ask("random value 1..1000000")
        command = server.ask("weather thunder")
        server.step()
        return {"before": before, "command": command, "after": server.ask("random value 1..1000000"),
                "saved": timers(server)}
    for i in range(8):
        context.case(f"chosen duration {i + 1}", duration)

    def natural():
        server.setup("weather clear 1s")
        server.step(125)
        saved = timers(server)
        wait = saved.get("rainTime", 0)
        if not 0 < wait <= 200000:
            return {"start": saved, "no usable countdown": True}
        client.quit()
        if wait > 12:
            server.sprint(wait - 12, timeout=180)
        return {"start": saved, "before join": timers(server)}

    context.case("next natural rain", natural)
    if client not in server.clients:
        client = enter()
        context.case("natural onset", lambda: follow(120))
