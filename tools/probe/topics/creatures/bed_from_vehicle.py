# SPDX-License-Identifier: AGPL-3.0-only
"""A player who uses a bed at night while riding.

Both halves of the state are read: where the player sleeps, and whether something still carries them.
"""
import re

PLAYER = "alice"


def run(context):
    server = context.server
    client = server.join(PLAYER)

    def field(target, path):
        """The value of a field of an entity, or None."""
        answer = server.ask(f"data get entity {target} {path}")
        match = re.search(r"entity data: (.*)$", answer[0]) if answer else None
        return match.group(1) if match else None

    def state():
        return {
            "sleeps": field(PLAYER, "SleepingX") is not None or field(PLAYER, "sleeping_pos") is not None,
            "position": field(PLAYER, "Pos"),
            "carried": bool(server.ask(f"execute as {PLAYER} on vehicle run data get entity @s OnGround")),
            "respawn": field(PLAYER, "SpawnX") is not None or field(PLAYER, "respawn") is not None,
        }

    def lie_down(case):
        server.setup("?ride alice dismount", "?kill @e[type=!player]", "time set 1000", "?fill 0 -61 0 16 -61 16 stone",
                     "?fill 0 -60 0 16 -56 16 air", "?spawnpoint alice 0 -60 0", f"gamemode survival {PLAYER}",
                     f"tp {PLAYER} 8.5 -60 8.5")
        server.sprint(5)
        server.setup("setblock 10 -60 8 red_bed[part=foot,facing=east]", "setblock 11 -60 8 red_bed[part=head,facing=east]",
                     f"time set {case.get('time', 18000)}")
        if case.get("mount"):
            server.setup(f"summon {case['mount']} 8.5 -60 8.5 {case.get('data', '')}".strip())
            server.sprint(2)
            server.setup(f"ride {PLAYER} mount @e[type={case['mount']},limit=1]")
        server.sprint(10)
        before = state()
        client.rows()
        client.use_on(10, -60, 8)
        client.rows()
        result = {"before": before, "after": state()}
        server.sprint(20)
        result["a second later"] = state()
        return result

    for case in context.data["cases"]:
        context.case(case["name"], lambda: lie_down(case), case.get("requires", ()))
