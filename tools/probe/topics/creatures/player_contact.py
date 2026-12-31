# SPDX-License-Identifier: AGPL-3.0-only
"""A player, or an item, in or on one block for a while. A player's value is the kinds of damage it was sent, whether
it lost health and whether frost is on it; an item's is whether it is still there."""
import re

PLAYER = "alice"


def run(context):
    server = context.server
    client = server.join(PLAYER)
    server.step(2)
    server.setup("time set midnight", "gamerule naturalRegeneration false")

    def read(path):
        match = re.search(r"entity data: (-?[\d.]+)", " ".join(server.ask(f"data get entity {PLAYER} {path}")))
        return float(match.group(1)) if match else None

    def scene(case):
        server.setup("?kill @e[type=!player]", f"gamemode creative {PLAYER}", f"tp {PLAYER} 14.5 -60 14.5", f"?effect clear {PLAYER}",
                     f"?clear {PLAYER}", f"effect give {PLAYER} instant_health 1 9", "?fill 6 -60 6 10 -58 10 air",
                     f"?fill 6 -61 6 10 -61 10 {case['under']}")
        server.step(25)
        while read("TicksFrozen"):   # frost of the case before
            server.step(20)
        server.setup(f"?effect clear {PLAYER}", *([f"setblock 8 -60 8 {case['block']}"] if case["block"] != "air" else []))

    def item(case):
        scene(case)
        server.setup(f"summon item 8.5 -58.5 8.5 {{Item:{{id:\"minecraft:{case['item']}\",count:1}},Motion:[0d,0d,0d]}}")
        server.step(case["ticks"])
        return "Test passed" in " ".join(server.ask("execute if entity @e[type=item]"))

    def player(case):
        scene(case)
        if case.get("wear"):
            slot, _, worn = case["wear"].partition(" ")
            server.setup(f"item replace entity {PLAYER} armor.{slot} with {worn}")
        if case.get("effect"):
            server.setup(f"effect give {PLAYER} {case['effect']}")
        client.sneak(bool(case.get("sneak")))
        client.rows()
        server.setup(f"gamemode survival {PLAYER}", f"tp {PLAYER} 8.5 -60 8.5")
        client.rows()

        def place(x):
            client.send("position", x=x, y=-60.0, z=8.5, flags={"onGround": True, "hasHorizontalCollision": False})
        place(8.5)
        before, frozen = read("Health"), 0
        for part in range(case["ticks"] // 10):
            if case.get("move"):
                for x in (8.52, 8.55, 8.58, 8.54, 8.5):
                    place(x)
            server.step(10)
            frozen = max(frozen, read("TicksFrozen") or 0)
        after = read("Health")
        rows = client.rows()
        client.sneak(False)
        health = [before] + [params["health"] for _, packet, params in rows if packet == "update_health"]
        return {"hurt": after < before, "losses": sorted({round(old - new, 3) for old, new in zip(health, health[1:]) if new < old}),
                "frost": frozen > 0, "frozen through": frozen >= 140,
                "damage types": sorted({params["sourceTypeId"] for _, packet, params in rows
                                        if packet == "damage_event" and params.get("entityId") == client.entity})}

    for case in ({**context.data["defaults"], **case} for case in context.data["cases"]):
        context.case(case["name"], lambda: (item if "item" in case else player)(case))
