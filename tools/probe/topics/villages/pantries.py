# SPDX-License-Identifier: AGPL-3.0-only
"""Compare losses from the donor with the recipient's gain and loose items. A throw without
pickup separates sharing from mob griefing. Seed use, composter level and bone meal distinguish
working from merely holding wheat. Wait for a courtship signal before disturbing the spare bed.
Status 12 is the candidate signal used in village_life. Record the actual packets in
20-tick windows. Without that signal the timing of an interruption remains unconfirmed. A child with a home means the reservation succeeded. A cost
without birth means food was committed earlier. Status packets retain the signs of courtship.
Seed 421, four runs per food and threshold, eight per disruption and composting treatment.
"""
from probekit.merchants import resident
from probekit.scenes import Scene, bed, entity, hall, history, journal

FOOD = "Inventory FoodLevel Brain"


def prepare(context):
    tests = [f"execute if block 1 -60 2 composter[level={i}] run data modify storage scene:now state.level set value {i}"
             for i in range(9)]
    journal(context, {"one": ("@e[tag=one,limit=1]", FOOD), "two": ("@e[tag=two,limit=1]", FOOD),
                      "child": ("@e[type=villager,tag=!one,tag=!two,limit=1]", FOOD + " Age"),
                      "item": ("@e[type=item,limit=1]", "Item Thrower")}, tests)


def run(context):
    server = context.server
    stage = Scene(context, "alice")
    stage.setup("gamemode spectator alice", "tp alice 4.5 -60 4.5")

    def reset(day, grief=True):
        stage.setup("?kill @e[type=!player]", f"time set {day}")
        server.step(21)
        hall(server, width=8, depth=8)
        server.rules(mob_griefing=grief)
        stage.setup("?kill @e[type=!player]")
        stage.take()

    def villager(label, food, job="nitwit"):
        items = ",".join(context.version.item(kind, count) for kind, count in food)
        return stage.summon("villager", 2.5 if label == "one" else 4.5, -60, 2.5,
                            f'Tags:["{label}"],CanPickUpLoot:1b,Inventory:[{items}],Xp:20,' + resident(job))

    def share(food, count, full=False, grief=True):
        reset(10000, grief)
        villager("one", [(food, count)])
        villager("two", [("wheat_seeds", 64)]*8 if full else [])
        return history(server, 1400, batch=350)

    def compost(grief):
        reset(3000, grief)
        stage.setup("setblock 1 -60 2 composter")
        villager("one", [("wheat", 24), ("wheat_seeds", 64), ("beetroot_seeds", 64)], "farmer")
        return history(server, 2400, batch=400)

    def pair(food, count, action):
        reset(1000)
        for x in (1, 4, 7):
            stage.setup(*bed(x, 6))
        parents = [villager(name, [(food, count)]) for name in ("one", "two")]
        result = {"start": [], "views": [], "signal": None}
        if action != "free":
            ids = [stage.id(who) for who in parents]
            for _ in range(50):
                result["start"] += history(server, 20)
                heard = stage.take()
                result["views"].append([server.game_time(), heard])
                if any(name == "entity_status" and p.get("entityId") in ids and p.get("entityStatus") == 12
                       for name, p in heard.get("alice", ())):
                    result["signal"] = server.game_time()
                    break
        result["start"] += history(server, 180)
        result["views"].append([server.game_time(), stage.take()])
        result["parents"] = [entity(server, who, FOOD + " Age") for who in parents]
        homes = [p.get("Brain", {}).get("memories", {}).get("minecraft:home", {}).get("value", {}).get("pos") for p in result["parents"]]
        spare = next(x for x in (7, 4, 1) if [x, -60, 6] not in homes)
        result["spare"] = spare
        if action == "occupied":
            stage.setup(f"setblock {spare} -60 6 red_bed[facing=north,part=head,occupied=true]",
                        f"?setblock {spare} -60 7 red_bed[facing=north,part=foot,occupied=true]")
        elif action == "blocked":
            stage.setup(f"fill {spare} -59 6 {spare} -58 7 stone")
        elif action == "kill":
            stage.setup(f"kill {parents[0]}")
        result["after"] = history(server, 1000)
        result["end"] = [entity(server, who, FOOD + " Age") for who in parents]
        result["later views"] = stage.take()
        return result

    for i in range(4):
        for food, need in (("bread", 3), ("carrot", 12), ("potato", 12), ("beetroot", 12)):
            for count in (need-1, need):
                context.case(f"{count} {food} each trial {i}", lambda: pair(food, count, "free"))
            for count in (need*2-1, need*2, need*2+1, 64):
                context.case(f"share {count} {food} trial {i}", lambda: share(food, count))
    for i in range(8):
        context.case(f"full recipient trial {i}", lambda: share("bread", 64, full=True))
        context.case(f"no griefing trial {i}", lambda: share("bread", 64, grief=False))
        for grief in (False, True):
            context.case(f"seeds griefing {grief} trial {i}", lambda: compost(grief))
        for action in ("occupied", "blocked", "kill"):
            context.case(f"3 bread then {action} trial {i}", lambda: pair("bread", 3, action))
