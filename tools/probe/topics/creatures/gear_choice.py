# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718. What a creature that picks up gear does with an item at its feet.
Each one stands alone in a glass cell, holds or wears one thing and is offered another.
"kept" has the slot and what is left in the cell 20 turns later: an unchanged slot with the offer
still there is a refusal, an empty cell is a taken offer without an old item worth dropping.
The reach trials offer items at distances from one that cannot walk and read every turn.
"""
from probekit import field

HELD = ("", "wooden_sword", "golden_sword", "stone_sword", "iron_sword", "diamond_sword", "bow", "crossbow", "trident",
        "iron_axe", "diamond_axe", "iron_pickaxe", "wooden_hoe", "mace", "stick", "shield")
OFFERED = (*HELD[1:], "netherite_sword", "golden_axe", "iron_shovel", "fishing_rod", "egg", "turtle_egg", "torch",
           "rotten_flesh", "totem_of_undying", "carved_pumpkin", "white_banner", "gold_ingot", "glow_ink_sac", "ink_sac", "elytra",
           "saddle", "iron_horse_armor", "white_carpet")
WORN = ("", "leather_helmet", "golden_helmet", "chainmail_helmet", "iron_helmet", "diamond_helmet", "netherite_helmet",
        "turtle_helmet", "carved_pumpkin", "skeleton_skull")
MADE = ("", "[damage=100]", "[damage=20]", "[enchantments={unbreaking:1}]", "[enchantments={unbreaking:3}]",
        "[enchantments={unbreaking:1,mending:1}]", '[custom_name="x"]', "[enchantments={vanishing_curse:1}]",
        "[repair_cost=3]")
KINDS = ("zombie", "skeleton", "drowned", "wither_skeleton", "zombified_piglin", "piglin", "pillager")
SIDE = 23


def trials():
    """Name, kind, slot and pairs of each case."""
    for kind in KINDS:
        yield f"{kind} weapons", kind, "weapon.mainhand", [(a, b) for a in HELD for b in OFFERED]
    for kind in ("zombie", "skeleton", "piglin"):
        yield f"{kind} helmets", kind, "armor.head", [(a, b) for a in WORN for b in WORN[1:]]
    for item, slot in (("iron_sword", "weapon.mainhand"), ("iron_chestplate", "armor.chest"), ("bow", "weapon.mainhand")):
        for kind in ("zombie", "skeleton"):
            yield f"{kind} {item} variants", kind, slot, [(item + a, item + b) for a in MADE for b in MADE]


def spot(i):
    return 2 * (i % SIDE) - 15, 2 * (i // SIDE) - 15


def prepare(context):
    old = context.version.form("enchantments") == "levels"

    def item(name):
        for short in ("unbreaking", "mending", "vanishing_curse"):
            name = name.replace(short, f'"minecraft:{short}"')
        return name.replace("={", "={levels:{").replace("}]", "}}]").replace('"x"', "'\"x\"'") if old else name

    files = {}
    for n, (_, kind, slot, pairs) in enumerate(trials()):
        put, offer = [], []
        for i, (held, given) in enumerate(pairs):
            x, z = spot(i)
            put += [f"fill {x} -60 {z} {x} -59 {z} air",
                    f'summon {kind} {x + .5} -60 {z + .5} {{CanPickUpLoot:1b,IsBaby:0b,PersistenceRequired:0b,Tags:["subject","c{i}"]}}',
                    *(f"item replace entity @e[tag=c{i},limit=1] {place} with air" for place in
                      ("weapon.mainhand", "weapon.offhand", "armor.head", "armor.chest", "armor.legs", "armor.feet")),
                    f"item replace entity @e[tag=c{i},limit=1] {slot} with {item(held) or 'air'}"]
            offer += [f'summon item {x + .5} -60 {z + .5} {{Item:{{id:"minecraft:stone",count:1}},PickupDelay:32767s,Tags:["subject","o{i}"]}}',
                      f"item replace entity @e[tag=o{i},limit=1] contents with {item(given)}"]
        files[f"function:field/put{n}.mcfunction"] = "\n".join(put) + "\n"
        files[f"function:field/offer{n}.mcfunction"] = "\n".join(offer) + "\n"
    field.prepare(context, ("Pos", "PersistenceRequired", "Item", "Age", *field.GEAR),
                  kinds=(*KINDS, "item"), events=True, files=files)


def run(context):
    s = context.server
    alice = s.join("alice")
    s.setup("tick rate 500", "gamemode creative alice", "?difficulty normal", "time set midnight", "?gamerule maxCommandChainLength 1000000")

    def choices(n, pairs):
        field.clear(s)
        s.setup("fill -16 -60 -16 31 -58 31 glass", "tp alice 8.5 -56 8.5", f"function field:put{n}")
        s.step(5)
        s.setup(f"function field:offer{n}", "?execute as @e[type=item] run data modify entity @s PickupDelay set value 0s")
        s.step(20)
        cells = {spot(i): i for i in range(len(pairs))}
        kept = [[] for _ in pairs]
        for row in field.measure(context, 1)["rows"]:
            x, _, z = row.pop("Pos")
            i = cells.get((int(x // 1), int(z // 1)))
            if row["t"] == 1 and i is not None:
                kept[i].append({k: v for k, v in row.items() if k not in ("t", "Tags")})
        return {"pairs": [[a, b, rows] for (a, b), rows in zip(pairs, kept)]}

    for n, (name, _, _, pairs) in enumerate(trials()):
        context.case(name, lambda: choices(n, pairs))

    def reach(kind="zombie", offers=(), traits="", rules=(), ticks=12, item="iron_sword", delay=0, count=1):
        field.clear(s)
        s.setup("fill -16 -60 -16 31 -52 31 air", "tp alice 8.5 -60 12.5", *rules,
                f'summon {kind} 0.5 -60 0.5 {{CanPickUpLoot:1b,IsBaby:0b,PersistenceRequired:0b,Tags:["subject","body"],'
                f'attributes:[{{id:"minecraft:movement_speed",base:0.0}}]{traits}}}',
                "?item replace entity @e[tag=body] weapon.mainhand with air")
        alice.look(0, 0)
        s.step(5)
        s.setup(*(f'summon item {.5 + x} {-60 + y} {.5 + z} {{Item:{{id:"minecraft:{item}",count:{count}}},PickupDelay:{delay}s,NoGravity:1b,'
                  f'Tags:["subject"]}}' for x, y, z in offers))
        result = field.measure(context, ticks, viewers=(alice,))
        s.setup("?gamerule mobGriefing true")
        return result

    for x in (.5, .9, 1.2, 1.3, 1.4, 1.5, 1.6, 2.):
        context.case(f"{x} blocks east", lambda: reach(offers=[(x, 0, 0)]))
        context.case(f"{x} blocks south east", lambda: reach(offers=[(x, 0, x)]))
    for y in (-.5, -.2, .5, 1., 1.5, 1.9, 2., 2.5, 3.):
        context.case(f"{y} blocks up", lambda: reach(offers=[(0, y, 0)]))
    context.case("without griefing", lambda: reach(offers=[(0, 0, 0)], rules=("?gamerule mobGriefing false",)))
    context.case("not one that picks up", lambda: reach(offers=[(0, 0, 0)], traits=",CanPickUpLoot:0b"))
    context.case("without a mind", lambda: reach(offers=[(0, 0, 0)], traits=",NoAI:1b"))
    context.case("three swords", lambda: reach(offers=[(0, 0, 0), (.3, 0, 0), (-.3, 0, 0)]))
    context.case("a stack", lambda: reach(offers=[(0, 0, 0)], item="stick", count=5))
    context.case("with a delay", lambda: reach(offers=[(0, 0, 0)], delay=6))
    context.case("small one", lambda: reach(offers=[(0, 0, 0), (1.1, 0, 0), (1.25, 0, 0)], traits=",IsBaby:1b"))
