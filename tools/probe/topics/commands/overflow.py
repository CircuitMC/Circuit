# SPDX-License-Identifier: AGPL-3.0-only
"""Each modifier is finite, their combination is not.

"undefined" adds the largest numbers twice and takes the whole total away, "multiples" does the same with multiples of the
base, "above" and "below" leave the range at one end only. Every attribute is read on a body that has it, on a cow that is
summoned with the list, and on a player who wears it. Afterwards the bodies live for some ticks, are saved and come back.
"""
from probekit.scene import entities, restart

BIG = "17" + "0" * 307
SETS = {
    "undefined": (("a", BIG, "add_value"), ("b", BIG, "add_value"), ("c", "-1", "add_multiplied_total")),
    "multiples": (("a", BIG, "add_multiplied_base"), ("b", BIG, "add_multiplied_base"), ("c", "-1", "add_multiplied_total")),
    "above": (("a", BIG, "add_value"), ("b", BIG, "add_value")),
    "below": (("a", "-" + BIG, "add_value"), ("b", "-" + BIG, "add_value")),
}
BODIES = ("player", "zombie", "cow", "bee", "horse", "happy_ghast")
KEYS = ("id", "Pos", "Motion", "Health", "AbsorptionAmount", "attributes", "equipment", "ArmorItems", "Inventory")


def listed(key, entries):
    return "[" + ",".join(f'{{type:"minecraft:{key}",id:"t:{name}",amount:{"-" if amount[0] == "-" else ""}'
                          f'{"1.7e308" if len(amount) > 9 else amount.lstrip("-")}d,operation:"{operation}",slot:"any"}}'
                          for name, amount, operation in entries) + "]"


def run(context):
    s = context.server
    alice = s.join("alice")
    s.setup("gamemode creative alice", "tp alice 2.5 -60 2.5")
    known = sorted(name.removeprefix("minecraft:") for name in context.reports.names("attribute").values())
    kinds = set(name.removeprefix("minecraft:") for name in context.reports.names("entity_type").values())

    def clear():
        s.setup("?kill @e[type=!player]")
        s.step(21)

    def shape(row):
        return {key: row[key] for key in KEYS if key in row}

    for label, entries in SETS.items():
        def values():
            clear()
            result = {}
            for kind in BODIES:
                if kind not in kinds:
                    continue
                who = "alice" if kind == "player" else "@e[tag=it,limit=1]"
                if kind != "player":
                    s.setup(f"summon {kind} 8.5 -60 8.5 {{NoAI:1b,NoGravity:1b,Silent:1b,Tags:[it]}}")
                    s.step(1)
                for key in known:
                    if any("has no attribute" in line for line in s.ask(f"attribute {who} {key} get")):
                        continue
                    s.setup(*(f"attribute {who} {key} modifier add t:{name} {amount} {operation}" for name, amount, operation in entries))
                    result[f"{kind} {key}"] = s.ask(f"attribute {who} {key} get")
                    s.setup(*(f"attribute {who} {key} modifier remove t:{name}" for name, *_ in entries))
                if kind != "player":
                    clear()
            return result
        context.case(f"{label}: read", values)

    def worn():
        result = {}
        for key in known:
            s.setup(f"item replace entity alice armor.head with iron_helmet[attribute_modifiers={listed(key, SETS['undefined'])}]")
            s.step(2)
            result[key] = s.ask(f"attribute alice {key} get")
        s.setup("item replace entity alice armor.head with air")
        return result
    context.case("undefined: worn by a player", worn)

    def dressed():
        clear()
        result = {}
        for key in known:
            s.setup(f"summon zombie 8.5 -60 8.5 {{NoAI:1b,Tags:[it]}}",
                    f"item replace entity @e[tag=it] armor.head with iron_helmet[attribute_modifiers={listed(key, SETS['undefined'])}]")
            s.step(2)
            result[key] = s.ask(f"attribute @e[tag=it,limit=1] {key} get")
            s.setup("?kill @e[tag=it]")
            s.step(21)
        return result
    context.case("undefined: worn by a zombie", dressed)

    def summoned():
        """Every attribute on its own cow: where it is, before and after the world was closed."""
        clear()
        for i, key in enumerate(known):
            mods = ",".join(f'{{id:"t:{name}",amount:{"1.7e308" if len(amount) > 9 else amount}d,operation:"{operation}"}}'
                            for name, amount, operation in SETS["undefined"])
            s.setup(f'?summon cow {4 * (i % 8)}.5 -58 {8 + 4 * (i // 8)}.5 {{NoAI:1b,Tags:["{key}"],attributes:[{{id:"minecraft:{key}",base:0.5d,modifiers:[{mods}]}}]}}')

        def read():
            return {row["Tags"][0]: shape(row) for row in entities(s.ask("execute as @e[type=cow] run data get entity @s"))}
        s.step(1)
        first = read()
        s.setup("?execute as @e[type=cow] run data merge entity @s {NoAI:0b}")
        s.step(20)
        later = read()
        values = {key: s.ask(f"attribute @e[type=cow,tag={key},limit=1] {key} get") for key in known}
        restart(s)
        s.step(2)
        return {"first": first, "later": later, "values": values, "reopened": read()}
    context.case("undefined: cows summoned with it", summoned)
