# SPDX-License-Identifier: AGPL-3.0-only
"""Compare the actual offers and both listeners at opening and closing, through night and
sunrise. A stationary timer while shopping means a reserved merchant cannot time out.
A drink without an effect or an effect without equipment is a different transition.
Compare each llama's delay with the trader's before and after separating one. A target
retained only under one input spelling or shape identifies which saved fields to read.
Seed 397, eight caravans per customer treatment, one per frozen target representation.
"""
from probekit.merchants import open_window
from probekit.scenes import BODY, MENU, Scene, entity, hall, history, journal, unload, value

TARGET = "UUID WanderTarget wander_target PatrolTarget patrol_target Patrolling DespawnDelay"
TRADER = "DespawnDelay active_effects HandItems equipment Invisible"
LLAMA = "DespawnDelay leash"


def prepare(context):
    journal(context, {"trader": ("@e[type=wandering_trader,limit=1]", TRADER),
                      "near": ("@e[tag=near,limit=1]", LLAMA), "far": ("@e[tag=far,limit=1]", LLAMA)})


def run(context):
    server = context.server
    stage = Scene(context, "alice", "bob", packets=BODY + MENU)

    def caravan(action):
        stage.clear((.5, .5), (3.5, .5))
        stage.setup("time set 6000", "fill -1 -60 1 2 -60 4 oak_fence", "fill 0 -60 2 1 -60 3 air")
        who = stage.summon("wandering_trader", .5, -60, 2.5, "DespawnDelay:450")
        identity = ",".join(map(str, value(server.ask(f"data get entity {who} UUID"))))
        for label, x in (("near", -2), ("far", 3)):
            stage.summon("trader_llama", x+.5, -60, 2.5, f'Tags:["{label}"],DespawnDelay:470,leash:{{UUID:[I;{identity}]}}')
        server.step(3)
        result = {"stock": value(server.ask(f"data get entity {who} Offers.Recipes"))}
        window, result["open"] = open_window(stage, who)
        if action == "close":
            stage.players["alice"].close(window)
        stage.setup("time set midnight")
        result["night"] = history(server, 80)
        result["views"] = stage.take()
        if action == "disconnect":
            stage.players.pop("alice").quit()
        elif action == "stay":
            stage.players["alice"].close(window)
        stage.setup("tp @e[tag=far] 25.5 -60 2.5")
        try:
            result["separated"] = history(server, 120)
            result["after"] = stage.take()
            stage.setup("time set 1000")
            result["day"] = history(server, 400)
            result["morning"] = stage.take()
        finally:
            if "alice" not in stage.players:
                stage.players["alice"] = server.join("alice", want=("advancements",))
                server.step(3)
        return result

    for action in ("close", "stay", "disconnect"):
        for i in range(8):
            context.case(f"{action} trial {i}", lambda: caravan(action))

    def legacy(kind, key, coords):
        stage.clear((.5, .5), (3.5, .5))
        hall(server)
        who = stage.summon(kind, 3.5, -60, 3.5, f"NoAI:1b,PersistenceRequired:1b,{key}:{coords}")
        server.step(3)
        before = entity(server, who, TARGET)
        away = unload(stage, 0, 0, [who], lambda: server.step(60))
        return {"before": before, "away": away, "returned": entity(server, who, TARGET)}

    for kind, keys in (("wandering_trader", ("WanderTarget", "wander_target")), ("pillager", ("PatrolTarget", "patrol_target"))):
        for key in keys:
            for coords in ("[I;5,-60,7]", "{X:5,Y:-60,Z:7}", "[5,-60,7]"):
                context.case(f"{kind} {key} {coords}", lambda: legacy(kind, key, coords))
