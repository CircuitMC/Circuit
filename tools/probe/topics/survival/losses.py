# SPDX-License-Identifier: AGPL-3.0-only
"""One command per fall history, then independent deaths on the seed and count in the definition.

Compare both chat and the victim's death key after the identical fall command. A
different key only after real descent requires combat history. Failed damage during
spawn protection is a separate answer. For drops compare raw horizontal angles with
eight fixed rays, item and orb spawn order with selection order, and totals before
and after a verified unload. The cursor diamond has no other source.
"""
from probekit.survival import Trial, checked, full, move, passed, respawn

BODY = ("Health", "Inventory", "XpLevel", "XpTotal", "Pos")
EDGE = 511
FIELDS = ("UUID", "Item", "Value", "Count", "Pos", "Motion", "Age", "PickupDelay")


def run(context):
    server = context.server
    trial = Trial(context, "watch", rate=80)
    server.setup("gamerule naturalRegeneration false", "gamerule spawnChunkRadius 0", "gamerule spawnRadius 0",
                 "setworldspawn 0 -60 0", "tp watch 3.5 -60 0.5")
    alice = trial.players["alice"] = server.join("alice")

    def fall():
        reply = checked(server.ask("damage alice 100 minecraft:fall"))
        result = {"reply": reply, "events": trial.events(), **trial.data("alice", ("Health",))}
        if result["Health"] <= 0:
            respawn(alice)
        return result

    context.case("on joining", fall)
    server.setup("kill alice")
    respawn(alice)
    context.case("on respawn", fall)
    server.step(70)
    context.case("at rest", fall)

    def landing():
        server.setup("tp alice 0.5 -54 0.5", "effect give alice instant_health 1 8")
        server.step(65)
        alice.rows()
        distance = context.version.name("player_field", "fall_distance")
        course = trial.course([[move(.5, y, .5, y == -60)] for y in (-54.2, -55, -56, -57, -58, -59, -60)],
                              ("Health", "Pos", distance))
        return {"landing": course, **fall()}

    context.case("after a real fall", landing)

    def lying():
        return {kind: trial.entities(kind, FIELDS) for kind in ("item", "experience_orb")}

    def death():
        server.load(EDGE, 0, EDGE + 1, 0)
        server.setup("gamerule keepInventory false", "?kill @e[type=item]", "?kill @e[type=experience_orb]",
                     "spawnpoint alice 0 -60 0", "tp alice 511.95 -60 0.5", "tp watch 514.5 -60 1.5",
                     "?clear alice", "experience set alice 0 points", "experience set alice 20 levels",
                     *full("alice"), "item replace entity alice hotbar.8 with diamond",
                     *(f"item replace entity alice armor.{slot} with iron_{part}" for slot, part in
                       zip(("head", "chest", "legs", "feet"), ("helmet", "chestplate", "leggings", "boots"))),
                     "item replace entity alice weapon.offhand with shield")
        server.step(65)
        for client in trial.players.values():
            client.look(0, 0)
        trial.events()
        alice.click(0, 44)
        cursor = trial.events(extra=("window_items", "set_cursor_item", "set_slot"))
        server.setup("item replace entity alice hotbar.8 with stone 64")
        before = trial.data("alice", BODY)
        server.setup("kill alice")
        initial = lying()
        server.step(2)
        events = trial.events()
        respawn(alice)
        server.setup("tp watch 4.5 -60 1.5", "forceload remove 511 0 512 0")
        for client in trial.players.values():
            client.look(0, 0)
        for _ in range(30):
            server.step(20)
            loaded = [passed(server.ask(f"execute if loaded {x} -60 0")) for x in (EDGE, EDGE + 1)]
            if not any(loaded):
                break
        server.load(EDGE, 0, EDGE + 1, 0)
        server.step(5)
        after = lying()
        server.setup("tp alice 511.95 -60 0.5")
        alice.rows()
        alice.look(0, 0)
        server.step(100)
        return {"before": before, "cursor": cursor, "initial": initial, "events": events, "loaded while away": loaded,
                "after reload": after, "collected": trial.data("alice", BODY), "remaining": lying()}

    for number in range(context.data["defaults"]["deaths"]):
        context.case(f"death on edge {number + 1}", death)
