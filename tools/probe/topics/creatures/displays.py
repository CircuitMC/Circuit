# SPDX-License-Identifier: AGPL-3.0-only
"""First check that a body appeared. A failed placement without a use increment differs
from a successful one without credit. Compare both clients after each operation with the
frame's saved item, rotation and the stack on the ground. Seed 479, four fresh placements
of each kind and mode including a cow blocking the stand's space.
"""
from probekit.scenes import BODY, MENU, Scene, entities, entity, handle, player_slots


def run(context):
    server = context.server
    stage = Scene(context, "alice", "bob", packets=BODY + MENU)
    alice = stage.players["alice"]
    counts = {}

    def used(kind):
        counts.update(stage.stats("alice", "used", "item"))
        return counts.get(kind, 0)

    def place(kind, mode, blocked):
        stage.clear((.5, .5), (3.5, 1.5))
        stage.setup(f"gamemode {mode} alice")
        if blocked:
            stage.summon("cow", .5, -60, 2.5, "NoAI:1b")
        if kind != "armor_stand":
            stage.setup("setblock 0 -59 3 stone")
        stage.hold("alice", f"{kind} 2")
        server.step(3)
        start = used(kind)
        stage.take()
        if kind == "armor_stand":
            alice.use_on(0, -61, 2, cursor=(.5, 1, .5))
        else:
            alice.use_on(0, -59, 3, face=2, cursor=(.5, .5, 0))
        server.step(2)
        view = stage.take()
        result = {"used": used(kind) - start, "view": view, "inventory": player_slots(server),
                  "bodies": entities(server, f"@e[type={kind}]", "UUID Pos Item ItemRotation Facing")}
        if kind == "armor_stand" or not result["bodies"]:
            return result
        target = handle(result["bodies"][0]["UUID"])
        stage.hold("alice", "diamond 3")
        for action in ("insert", "rotate", "remove"):
            if action == "remove":
                stage.attack("alice", target)
            else:
                stage.interact("alice", target)
            server.step(2)
            result[action] = {"frame": entity(server, target, "Item ItemRotation"), "inventory": player_slots(server),
                              "drops": entities(server, "@e[type=item]", "Item Pos"), "view": stage.take()}
        return result

    for mode in ("survival", "creative"):
        for kind in ("armor_stand", "item_frame", "glow_item_frame"):
            for blocked in ((False, True) if kind == "armor_stand" else (False,)):
                for i in range(4):
                    context.case(f"{mode} {kind} blocked {blocked} trial {i}", lambda: place(kind, mode, blocked))
