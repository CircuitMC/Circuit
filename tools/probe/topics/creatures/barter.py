# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718, eight salts per offer or interruption. Hand and ground ingots distinguish interaction
from pickup. Compare both hands, inventory and loose stacks with a full bag, shield or baby.
Time tick 119 from actual offhand gold. A payment after interruption implies retained admiration,
a returned ingot implies cancellation. Check whether the sequence moved even if no reward survived.
"""
from probekit import field, journeys
from probekit.stage import Stage

SEQUENCE = "minecraft:gameplay/piglin_bartering"


def prepare(context):
    field.prepare(context, (*field.BODY, *field.GEAR, "Inventory", "Brain", "IsBaby", "Item", "PickupDelay",
                            "PortalCooldown", "SelectedItem"), events=True, targets=True,
                  selectors=("@e[tag=subject]", "@e[type=item]", "alice"), kinds=("piglin", "item", "player"),
                  extra=("execute if dimension minecraft:the_nether run data modify storage field:tmp r.nether set value 1b",))


def run(context):
    s = context.server
    stage = Stage(context, "alice", "bob")
    alice, bob = stage.players.values()
    s.setup("tick rate 500", "gamemode spectator bob", "gamemode survival alice", "effect give alice resistance infinite 4 true",
            "item replace entity alice armor.feet with golden_boots", "time set midnight", "tag alice add player")
    journeys.portal(s)
    places = [(alice, "0.5 -60 0.5"), (bob, "3.5 -58 2.5")]

    def exchange(by, state, interrupt, salt):
        field.clear(s)
        s.setup("tp alice 0.5 -60 0.5", "tp bob 3.5 -58 2.5")
        details = 'Tags:["subject"],IsImmuneToZombification:1b,PersistenceRequired:1b,CanPickUpLoot:1b'
        if state == "full":
            details += ",Inventory:[" + ",".join(context.version.item("stone", 64) for _ in range(8)) + "]"
        if state == "baby":
            details += ",IsBaby:1b"
        handle = stage.summon("piglin", .5, -60, 2.5, details)
        if state == "busy":
            stage.hold(handle, "golden_sword")
            stage.hold(handle, "shield", "weapon.offhand")
        stage.hold("alice", "gold_ingot 2" if by == "hand" else "air")
        s.setup(f"random reset {SEQUENCE} {salt} false false")
        s.step(2)
        target = stage.id(handle)

        def pay():
            if by == "hand":
                field.interact(alice, target)
            else:
                s.setup('summon item 0.5 -60 2.5 {Item:{id:"minecraft:gold_ingot",count:1},PickupDelay:0s}')

        def holding(_):
            return field.passed(s, f"items entity {handle} weapon.offhand gold_ingot")

        offer = field.measure(context, 40, viewers=(bob,), actions={0: pay}, until=holding, subject=True)
        # The command click happened before turn one. Ground pickup was observed after a turn.
        wait = 118 if by == "hand" else 119
        result = {"offer": offer}
        if offer["triggered"]:
            result["admiration"] = field.measure(context, wait, viewers=(bob,))
            if interrupt == "unload":
                result["leaving"] = journeys.unload(context, places)
            if interrupt == "portal":
                s.setup("execute in minecraft:the_nether run tp bob 3 67 3", f"tp {handle} 12.5 -60 0.5")
            if interrupt in ("damage", "death"):
                s.setup(f"damage {handle} {1 if interrupt == 'damage' else 1000} player_attack by alice")
            result["interruption"] = field.packets(context, bob.rows())
        result["after"] = field.measure(context, 150, viewers=(alice, bob) if interrupt == "portal" else (bob,))
        if interrupt == "portal":
            result["crossed"] = journeys.crossed(result["after"])
            s.setup("execute in minecraft:overworld run tp bob 3.5 -58 2.5")
        s.setup(f"execute store result storage field:draw n int 1 run random value 1..1000000000 {SEQUENCE}")
        result["next"] = field.data(s, "storage field:draw n")
        return result

    for by in ("hand", "ground"):
        for state, interrupt in [(name, "none") for name in ("plain", "busy", "full", "baby")] + [
                ("plain", action) for action in ("damage", "death", "unload", "portal")]:
            for salt in range(8):
                context.case(f"{by} {state} {interrupt} salt {salt}", lambda: exchange(by, state, interrupt, salt))
