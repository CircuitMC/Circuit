# SPDX-License-Identifier: AGPL-3.0-only
"""Two identifiable input stacks are selected and both inventory holes refilled.
The result, offer uses and slots distinguish a failed shift-click from a sale. On interruption
account for each input in the original and destination dimensions, inventory and drops, then
look again after reconnect. Missing or duplicated stacks imply different close ordering.
The distant kill runs in one function. Record whether its destination really was unloaded.
Seed 389, one controlled sale per interruption and seller, plus an empty inventory control.
"""
from probekit.merchants import open_window, seller
from probekit.scenes import BODY, MENU, Scene, check, entities, entity, full_inventory, player_slots


def prepare(context):
    context.server.pack("refund", {"function:refund/far.mcfunction": "tp alice 3200.5 -60 3200.5\nkill alice\n"})


def run(context):
    server = context.server
    stage = Scene(context, "alice", "bob", packets=BODY + MENU)
    stage.setup("time set noon", "spawnpoint alice 0 -60 0", "execute in the_nether run forceload add 0 0")
    server.step(10)
    stage.setup("execute in the_nether run fill 0 99 0 4 103 4 stone hollow")

    def trial(kind, action):
        stage.setup("execute in overworld run tp alice 0.5 -60 0.5",
                    "?execute in the_nether run kill @e[type=item,distance=0..]")
        stage.clear((.5, .5), (3.5, .5))
        alice = stage.players["alice"]
        alice.request(op="respawn", value=True)
        who = seller(stage, kind, ",NoAI:1b")
        if action != "room":
            full_inventory(server, start=2)
        stage.hold("alice", "emerald 24")
        stage.hold("alice", "book 2", "hotbar.1")
        server.step(3)
        window, opened = open_window(stage, who)
        alice.send("select_trade", slot=0)
        result = {"open": opened, "chosen": stage.take(), "holes": player_slots(server)}
        if action != "room":
            full_inventory_top = ["item replace entity alice hotbar.0 with stone 64", "item replace entity alice hotbar.1 with stone 64"]
            stage.setup(*full_inventory_top)
        server.step()
        result["before"] = [player_slots(server), stage.take()]
        if action == "shift":
            alice.click(window, 2, mode=1)
            result["shift"] = [stage.take(), entity(server, who, "Offers")]
        if action in ("shift", "close", "room"):
            alice.close(window)
        elif action == "kill seller":
            stage.setup(f"kill {who}")
        elif action == "kill customer":
            stage.setup("kill alice")
        elif action == "disconnect":
            stage.players.pop("alice").quit()
        elif action == "dimension":
            stage.setup("execute in the_nether run tp alice 2.5 100 2.5")
        elif action == "distant kill":
            result["loaded"] = check(server, "loaded 3200 -60 3200")
            stage.setup("function refund:far")
        elif action == "seller away":
            stage.setup(f"tp {who} 3200.5 -60 3200.5")

        def balance():
            return {"inventory": player_slots(server) if "alice" in stage.players else None,
                    "drops": {dim: entities(server, "@e[type=item,distance=0..]", "Item Pos", dim)
                              for dim in ("overworld", "the_nether")}, "view": stage.take(),
                    "seller": entity(server, who, "Offers DespawnDelay Pos")}

        server.step(3)
        result["immediate"] = balance()
        if action in ("distant kill", "seller away"):
            result["loaded before inspection"] = check(server, "loaded 3200 -60 3200")
            server.load(3200, 3200, 3215, 3215)
        if "alice" in stage.players:
            stage.players.pop("alice").quit()
        server.step(5)
        stage.players["alice"] = server.join("alice", want=("advancements",))
        server.step(5)
        result["rejoined"] = balance()
        if action in ("distant kill", "seller away"):
            stage.setup("?kill @e[type=!player]", "forceload remove 3200 3200")
            server.step(60)
        return result

    for kind in ("villager", "wandering_trader"):
        for action in ("room", "close", "shift", "kill seller", "kill customer", "disconnect", "dimension", "seller away", "distant kill"):
            context.case(f"{kind} {action}", lambda: trial(kind, action))
