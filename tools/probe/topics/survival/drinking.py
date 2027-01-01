# SPDX-License-Identifier: AGPL-3.0-only
"""One full inventory per case, seed in the definition. Two drinks leave no empty slot.

A consume_item reward delivers the hit on the completion turn itself. Compare with a
hit on the last using_item callback and with a completed drink and a later hit.
A bottle on the ground, in a slot, or missing after respawn distinguishes dropping,
inserting or losing the remainder. Compare both inventory rules for a second copy
or a resurrected drink. A missing callback is reported separately from a death.
"""
from probekit import ProbeError
from probekit.survival import Trial, full, respawn, score


def prepare(context):
    files = {}
    for name, trigger, condition in (("sip", "using_item", "if score @s sips matches 32 if score @s hit matches 1"),
                                     ("finish", "consume_item", "if score @s hit matches 2")):
        files[f"advancement:drink/{name}.json"] = {
            "criteria": {"met": {"trigger": f"minecraft:{trigger}", "conditions": {"item": {"items": "minecraft:potion"}}}},
            "rewards": {"function": f"drink:{name}"}}
        counter = "sips" if name == "sip" else "finished"
        files[f"function:drink/{name}.mcfunction"] = "\n".join([
            f"advancement revoke @s only drink:{name}", f"scoreboard players add @s {counter} 1",
            f"execute {condition} run damage @s 100 generic"]) + "\n"
    context.server.pack("drink", files)


def run(context):
    server = context.server
    trial = Trial(context, "alice", "watch")
    alice = trial.players["alice"]
    server.setup(*(f"scoreboard objectives add {name} dummy" for name in ("hit", "sips", "finished")),
                 "spawnpoint alice 12 -60 12")

    def drink(keep, hit):
        server.setup("?kill @e[type=item]", "?clear alice", "tp alice 0.5 -60 0.5",
                     f"gamerule keepInventory {str(keep).lower()}", *full("alice", 1),
                     "item replace entity alice weapon.mainhand with potion[max_stack_size=2,potion_contents=water] 2",
                     f"scoreboard players set alice hit {hit}", "scoreboard players set alice sips 0",
                     "scoreboard players set alice finished 0")
        server.step(65)
        before = trial.data("alice", ("Health", "Inventory"))
        if len(before["Inventory"]) != 36:
            raise ProbeError("inventory not full")
        trial.events()
        alice.use(0, 0)
        alice.request(op="settle")
        server.step(38)
        if hit == 0:
            server.setup("damage alice 100 generic")
        counts = {key: score(server.ask(f"scoreboard players get alice {key}")) for key in ("sips", "finished")}
        result = {"before": before, **counts, "held": trial.data("alice", ("Health", "Inventory")),
                  "drops": trial.drops(), "events": trial.events()}
        if result["held"]["Health"] <= 0:
            respawn(alice)
            result.update(respawn=trial.data("alice", ("Health", "Inventory")), remaining=trial.drops())
        return result

    for keep in (False, True):
        for hit, when in enumerate(("after drinking", "on sip 32", "at completion")):
            context.case(f"keep inventory {keep}, lethal hit {when}", lambda: drink(keep, hit))
