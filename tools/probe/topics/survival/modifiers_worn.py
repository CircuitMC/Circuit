# SPDX-License-Identifier: AGPL-3.0-only
"""One answer per piece, group and slot. Refused commands are kept with their answer.

"placing" shows which slots a stick can take at all, so that a value of zero in the other
cases is not mistaken for a rule about modifiers. For equal ids read the value after each
step: the last piece put on may win, and taking one off may also take the other's.
"""
from probekit.survival import Trial

PIECES = {"head": "iron_helmet", "chest": "iron_chestplate", "legs": "iron_leggings", "feet": "iron_boots"}
GROUPS = ("any", "hand", "feet", "legs", "chest", "head", "armor", "body")


def worn(kind, amount, group="any", name="t:one"):
    return f'{kind}[attribute_modifiers=[{{type:"luck",id:"{name}",amount:{amount}d,operation:"add_value",slot:"{group}"}}]]'


def run(context):
    server = context.server
    trial = Trial(context, "alice", rate=60)

    def put(slot, what):
        answer = server.ask(f"item replace entity alice {slot} with {what}")
        server.step(2)
        return answer

    def luck():
        return server.ask("attribute alice luck get")

    def clean():
        server.setup("?clear alice")
        server.step(2)

    def placing():
        clean()
        return {slot: [put(f"armor.{slot}", "stick"), put(f"armor.{slot}", "iron_sword"), put(f"armor.{slot}", "iron_boots")]
                for slot in PIECES}

    context.case("placing", placing)

    def groups(slot):
        clean()
        rows = {}
        for group in GROUPS:
            put(f"armor.{slot}", worn(PIECES[slot], 3, group))
            rows[group] = [luck(), server.ask("attribute alice armor get")]
        put(f"armor.{slot}", "air")
        rows["in hand"] = [put("weapon.mainhand", worn(PIECES[slot], 3)), luck()]
        return rows

    for slot in PIECES:
        context.case(f"worn on the {slot}", lambda: groups(slot))

    def equal(steps):
        clean()
        rows = []
        for slot, amount in steps:
            place = "weapon." + slot if slot.endswith("hand") else "armor." + slot
            kind = PIECES.get(slot, "stick")
            put(place, "air" if amount is None else worn(kind, amount))
            rows.append([slot, amount, luck()])
        return rows

    for first, second in (("head", "feet"), ("feet", "head"), ("mainhand", "offhand"), ("offhand", "mainhand"), ("mainhand", "chest")):
        for gone in (0, 1):
            order = (first, second) if gone == 0 else (second, first)
            context.case(f"equal ids {first} then {second}, {order[0]} off first",
                         lambda: equal(((first, 3), (second, 5), (order[0], None), (order[1], None))))
    context.case("equal ids in one tick", lambda: [
        clean(), server.setup(f"item replace entity alice armor.head with {worn('iron_helmet', 3)}",
                              f"item replace entity alice armor.feet with {worn('iron_boots', 5)}"), server.step(2), luck()][-1])
