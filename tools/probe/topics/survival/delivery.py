# SPDX-License-Identifier: AGPL-3.0-only
"""Watch the pulse, trigger, delivery and reset independently. Compare source, destination
and ejected stacks for bulk vs one-at-a-time insertion, disabled slots and cart lookup.
Inventory plus two packet streams distinguish fallback ejection, no action and real use.
For buckets check water and the animal independently, including evaporation. For armour
compare the raised outlet to floor height, solo to competition and the reverse arrival
order. An unchanged brush with a scute is different from a failed brush.
World seed 173. One pulse per fixed setup, eight per bone meal, brush and contested
wearer setup. Launch jitter and pitch can vary. TNT is removed long before detonation.
"""
from probekit import ProbeError
from topics.survival.scene import Scene, changes, move, test, travel, value

CRAFTER = "crafter[orientation=east_up]"


def slots(items):
    return "Items:[" + ",".join(f'{{Slot:{n}b,id:"minecraft:{item}",count:{count}}}'
                                for n, item, count in items) + "]"


def run(context):
    s = Scene(context)
    server = s.server

    def pulse(read, prefix="", y=-60):
        s.step(2)
        s.flush()
        log = []
        for tick in range(11):
            if tick == 1 or tick == 6:
                s.setup(f"{prefix}setblock 7 {y} 8 {'redstone_block' if tick == 1 else 'air'}")
            if tick:
                s.step()
            changes(log, tick, [value(server.ask(f"{prefix}data get block 8 {y} 8")), read(),
                                s.items("the_nether" if prefix else "overworld"),
                                s.watch("entity_velocity", "entity_equipment")])
        return log

    def route(target):
        glass = target.startswith("stand")
        inputs = [(n, "glass", 1) for n in (0, 2, 4)] if glass else [(0, "oak_log", 1)]
        destination = {
            "stand empty": "brewing_stand",
            "stand two": "brewing_stand{" + slots([(0, "glass_bottle", 1), (2, "glass_bottle", 1)]) + "}",
            "other": "crafter{disabled_slots:[I;0,3,5,6,7,8]," + slots([(1, "oak_planks", 2), (4, "oak_planks", 1)]) + "}",
            "cart": "rail[shape=east_west]", "control": "chest"}[target]
        s.clear(f"setblock 9 -60 8 {destination}", f"setblock 8 -60 8 {CRAFTER}{{{slots(inputs)}}}")
        if target == "cart":
            s.setup("summon chest_minecart 9.5 -59.9375 8.5")
            return pulse(lambda: s.fields("entity @e[type=chest_minecart,limit=1]", "Items", "Pos"))
        return pulse(lambda: s.data("block 9 -60 8"))

    for target in ("stand empty", "stand two", "other", "cart", "control"):
        context.case(f"craft into {target}", lambda: route(target))
    for item in ("air", "dirt"):
        def fail():
            data = "" if item == "air" else "{" + slots([(0, item, 1)]) + "}"
            s.clear(f"setblock 8 -60 8 {CRAFTER}{data}")
            return pulse(lambda: s.check("block 8 -60 8 crafter[crafting=true]"))
        context.case(f"failed crafter {item}", fail)

    def dispense(item, outlet="air", nether=False):
        y, prefix = (150, "execute in minecraft:the_nether run ") if nether else (-60, "")
        if nether:
            s.setup(f"?{prefix}kill @e[type=!player,distance=0..]", f"?{prefix}fill 6 150 6 12 154 10 air",
                    f"?{prefix}kill @e[type=item,distance=0..]")
        else:
            s.clear()
        if item == "brush":
            s.setup("summon armadillo 9.5 -60 8.5 {Age:0,NoAI:1b,PersistenceRequired:1b}")
        if item == "bone_meal":
            s.setup("setblock 9 -61 8 farmland[moisture=7]")
        if outlet != "air":
            s.setup(f"{prefix}setblock 9 {y} 8 {outlet}")
        s.setup(f"{prefix}setblock 8 {y} 8 dispenser[facing=east]{{{slots([(0, item, 1)])}}}")

        def observe():
            kinds = {"tnt": "tnt", "oak_boat": "oak_boat", "minecart": "minecart", "brush": "armadillo",
                     "axolotl_bucket": "axolotl", "tadpole_bucket": "tadpole"}
            at = prefix.removesuffix("run ") if prefix else "execute "
            states = [f"block 9 {y} 8 {block}" for block in ("air", "water", "stone", "wheat")]
            if item in kinds:
                states.append(f"entity @e[type={kinds[item]},distance=0..]")
            return [test(lines) for lines in server.answers([f"{at}if {state}" for state in states], asking=True)]
        return pulse(observe, prefix, y)

    for item in ("tnt", "minecart", "oak_boat", "brush", "bone_meal"):
        context.case(f"dispense {item}", lambda: [dispense(item, "wheat" if item == "bone_meal" else "air")
                                                 for _ in range(8 if item in ("brush", "bone_meal") else 1)])

    def wear(raised, order):
        y = -59 if raised else -60
        s.clear(f"setblock 8 {y} 8 dispenser[facing=east]{{{slots([(0, 'iron_helmet', 1)])}}}")
        s.alice.sneak(True)
        try:
            # An armour stand is a second eligible wearer without a player's collision push.
            for actor in order:
                if actor == "a":
                    s.setup("tp alice 9.5 -60 8.5")
                    s.alice.rows()
                    move(s.alice, 9.5, -60, 8.5)
                else:
                    s.setup("summon armor_stand 9.7 -60 8.5 {NoGravity:1b}")

            def read():
                state = s.fields("entity alice", "Pos", "Inventory")
                if "b" in order:
                    state["stand"] = s.check("items entity @e[type=armor_stand,limit=1] armor.head iron_helmet")
                return state
            return pulse(read, y=y)
        finally:
            s.alice.sneak(False)

    for raised in (False, True):
        for order in ("a", "b", "ab", "ba"):
            context.case(f"raised {raised} wearer {order}", lambda: [wear(raised, order) for _ in range(8 if len(order) > 1 else 1)])

    for nether in (False, True):
        if nether:
            s.setup("execute in minecraft:the_nether run forceload add 8 8")
            for _ in range(100):
                if test(server.ask("execute in minecraft:the_nether if loaded 8 150 8")):
                    break
                s.step(5)
            else:
                raise ProbeError("Nether outlet never loaded")
            s.setup("execute in minecraft:the_nether run fill 4 149 4 14 149 14 stone")
            for client, z in zip(s.players, (11, 13)):
                travel(s, client, "the_nether", f"8.5 150 {z}.5")
        for item in ("axolotl_bucket", "tadpole_bucket"):
            for outlet in ("air", "water", "stone"):
                context.case(f"{item} into {outlet} nether {nether}", lambda: dispense(item, outlet, nether))
