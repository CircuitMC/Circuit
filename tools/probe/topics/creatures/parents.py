# SPDX-License-Identifier: AGPL-3.0-only
"""The west parent belongs to alice, the east one to bob unless stated. Vary insertion,
feeding order and feeder independently for cows. Each pet is fed by its owner. Compare the two statistics deltas with the advancement
log and the LoveCause of each parent. Consistently following one axis indicates priority,
a split calls for a distribution. Mixed collars and coats show whether inheritance is linked.
A birth after removing a parent means the other can finish alone. Read the actual precondition
at tick 59 before interpreting a missed birth. For the unload trial, both players leave
earlier while a ticket holds the pair. A child already present during ticket removal
invalidates a pre-birth interruption. Seed 349, eight pairs per ordering/interruption,
32 per coat pairing. The tick function samples before movement, including the first child tick.
"""
from probekit import ProbeError
from probekit.scenes import Scene, check, entity, history, journal, owner
from probekit.stage import trackers

PARENTS = "Age InLove LoveCause Health Owner CollarColor variant"
CHILD = "Age Owner Sitting CollarColor variant Color"


def prepare(context):
    context.server.pack("stage", trackers(bred=("bred_animals", {})))
    journal(context, {"west": ("@e[tag=west,limit=1]", "InLove Age"), "east": ("@e[tag=east,limit=1]", "InLove Age"),
                      "child": ("@e[type=!player,type=!experience_orb,type=!item,tag=!parent,limit=1]", CHILD)})


def run(context):
    server = context.server
    stage = Scene(context, "alice", "bob")
    players = ("alice", "bob")
    owners = [owner(stage, name) for name in players]
    identities = {name: stage.uuid(name) for name in players}
    stage.setup("time set noon")
    # Only changed statistics may be sent on the next request.
    totals = dict.fromkeys(players, 0)

    def scores():
        for name in players:
            totals[name] = stage.stats(name, "custom", "custom_stat").get("animals_bred", totals[name])
        return totals.copy()

    def pair(kind, order=0, first=0, swap=0, leave=None, same=False):
        stage.clear((0.5, 0.5), (1.5, 0.5))
        stage.setup("fill -2 -60 1 3 -60 4 oak_fence", "fill -1 -60 2 2 -60 3 air")
        coats = {"cat": ("black", "red"), "wolf": ("pale", "woods")}
        handles = {}
        for i in (order, 1-order):
            side = ("west", "east")[i]
            extra = f'Tags:["{side}","parent"]'
            if kind in coats:
                extra += f',{owners[0 if same else i]},variant:"minecraft:{coats[kind][i]}",CollarColor:{14 if i else 11}b'
            handles[i] = stage.summon(kind, i + .5, -60, 2.5, extra)
        food = {"cat": "cod", "wolf": "beef", "cow": "wheat"}[kind]
        for name in players:
            stage.hold(name, food + " 4")
        server.step(2)
        stage.events()
        before = scores()
        for i in (first, 1-first):
            stage.interact(players[0 if same else i ^ swap], handles[i])
        parents = [entity(server, handles[i], PARENTS) for i in range(2)]
        if leave in players:
            stage.players.pop(leave).quit()
        try:
            absence = []
            if leave == "unload":
                server.load(1600, 1600, 1615, 1615)
                stage.setup("tp alice 1600.5 -60 1600.5", "tp bob 1602.5 -60 1600.5")
                for client in stage.players.values():
                    client.look(0, 0)
            log = history(server, 59)
            at = [entity(server, handles[i], PARENTS) for i in range(2)]
            if leave == "death":
                stage.setup(f"kill {handles[0]}")
            elif leave == "unload":
                stage.setup("forceload remove all", "forceload add 1600 1600")
                try:
                    for _ in range(120):
                        loaded = check(server, "loaded 0 -60 2")
                        alive = [check(server, "entity " + h) for h in handles.values()]
                        child = check(server, "entity @e[type=cow,tag=!parent]")
                        absence.append([server.game_time(), loaded, alive, child])
                        if not loaded and not any(alive):
                            break
                        server.step()
                    else:
                        raise ProbeError("parents did not leave")
                    server.step(80)
                finally:
                    server.load(*context.data["world"]["load"])
                    stage.setup("forceload remove 1600 1600", "tp alice 0.5 -60 0.5", "tp bob 1.5 -60 0.5")
            log += history(server, 121)
            credit = stage.events()
        finally:
            if leave in players:
                stage.players[leave] = server.join(leave, want=("advancements",))
                server.step(5)
        after = scores()
        return {"feeders": identities, "after feeding": parents, "tick 59": at, "ticks": log, "events": credit, "absence": absence,
                "grew": {name: after[name] - before[name] for name in players}}

    for order in (0, 1):
        for first in (0, 1):
            for swap in (0, 1):
                for n in range(8):
                    context.case(f"cow summoned {order} first fed {first} first swap {swap} pair {n}",
                                 lambda: pair("cow", order, first, swap))
    for leave in ("alice", "bob", "death", "unload"):
        for n in range(8):
            context.case(f"cow {leave} pair {n}", lambda: pair("cow", leave=leave))
    for kind in ("cat", "wolf"):
        for same in (False, True):
            for n in range(32):
                context.case(f"{kind} same owner {same} pair {n}", lambda: pair(kind, n % 2, (n // 2) % 2, same=same))
