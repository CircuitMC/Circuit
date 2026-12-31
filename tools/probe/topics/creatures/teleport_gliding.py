# SPDX-License-Identifier: AGPL-3.0-only
"""Teleports and long steps of a player who glides.

The game is frozen: only the player's own turns go on, so what they throw keeps the speed it got.
"""
import re
import time

PLAYER = "alice"


def run(context):
    server = context.server
    client = server.join(PLAYER)
    server.setup(f"op {PLAYER}", "tick freeze", "?fill 0 -61 0 16 -61 16 stone")

    def field(target, path):
        """The value of a field of an entity, or None."""
        answer = server.ask(f"data get entity {target} {path}")
        match = re.search(r"entity data: (.*)$", answer[0]) if answer else None
        return match.group(1) if match else None

    def place():
        return [float(part.strip(" d")) for part in field(PLAYER, "Pos").strip("[]").split(",")]

    def step(x, y, z):
        return ["position", {"x": x, "y": y, "z": z, "flags": {"onGround": False, "hasHorizontalCollision": False}}]

    def stand(x, y, z):
        client.batch(step(x, y, z))

    def state():
        return {"gliding": field(PLAYER, "FallFlying"), "position": field(PLAYER, "Pos"),
                "dimension": field(PLAYER, "Dimension")}

    def rise(glide=True):
        server.setup("?kill @e[type=!player]", f"gamemode survival {PLAYER}", f"item replace entity {PLAYER} armor.chest with elytra",
                     f"execute in minecraft:overworld run tp {PLAYER} 8.5 -30 8.5 0 0")
        client.rows()
        stand(8.5, -30.1, 8.5)
        # The request ends a glide that still goes on.
        if glide != (field(PLAYER, "FallFlying") == "1b"):
            client.send("entity_action", entityId=client.entity, actionId="start_fall_flying", jumpBoost=0)
        client.rows()

    def teleport(case):
        rise()
        server.setup("summon pig 12.5 -60 10.5 {NoAI:1b}")
        before = state()
        if case.get("command"):
            server.setup(case["command"])
        client.rows()
        after = state()
        time.sleep(0.5)
        return {"before": before, "after": after, "half a second later": field(PLAYER, "FallFlying")}

    def stale(case):
        rise(case["glide"])
        old = place()
        client.batch(["chat_command", {"command": f"tp @s 8.5 {case['to']} 8.5"}], step(8.5, -30.2, 8.5))
        client.rows()
        return {"before": old, "after": place(), "gliding": field(PLAYER, "FallFlying")}

    def throw(case):
        rise()
        server.setup(f"item replace entity {PLAYER} weapon.mainhand with trident")
        client.sequence += 1
        client.send("use_item", hand=0, sequence=client.sequence, rotation={"x": 0.0, "y": 0.0})
        time.sleep(1.0)
        client.rows()
        x, y, z = place()
        if case["step"]:
            stand(x + case["step"], y, z)
        client.send("block_dig", status=5, location={"x": 0, "y": 0, "z": 0}, face=0, sequence=0)
        client.rows()
        # Without the random spread of a throw.
        motion = field("@e[type=trident,limit=1]", "Motion")
        along = round(float(motion.strip("[]").split(",")[0].strip(" d"))) if motion else None
        return {"moved": place()[0] - x, "speed of the trident along the step": along}

    kinds = {"tp": teleport, "stale": stale, "throw": throw}
    for case in context.data["cases"]:
        context.case(case["name"], lambda: kinds[case["kind"]](case), case.get("requires", ()))
