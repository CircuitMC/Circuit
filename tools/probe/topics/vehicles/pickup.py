# SPDX-License-Identifier: AGPL-3.0-only
"""Which kinds a cart and a boat take aboard by touch.

Every kind lies still in the way of an empty minecart on its own track, or beside an empty boat. `rides` names what ends on
what, `moved` tells how far the way was cleared. The last cases hand a cart what already carries others. Seed 1729.
"""
from probekit.scene import entities, samples

SKIP = {"player", "fishing_bobber", "ender_dragon", "wither", "lightning_bolt", "evoker_fangs", "eye_of_ender", "ominous_item_spawner",
        "area_effect_cloud", "painting", "leash_knot", "item_frame", "glow_item_frame", "giant"}
STILL = {"item": "Item:{id:stone,count:1},PickupDelay:32767s", "item_display": "item:{id:stone,count:1}", "falling_block": "BlockState:{Name:sand},Time:1",
         "tnt": "fuse:400", "experience_orb": "Value:3", "block_display": "block_state:{Name:stone}"}


def tree(row):
    return {"tags": row.get("Tags"), "Pos": row["Pos"], "Passengers": [tree(one) for one in row.get("Passengers", [])]}


def run(context):
    s = context.server
    kinds = sorted(set(context.reports.names("entity_type").values()) - SKIP)
    s.setup("tick rate 200")
    viewer = s.join("bob")
    s.setup("gamemode spectator bob", "tp bob 42.5 20 42.5")
    s.step(3)

    def census():
        found = {}
        for row in entities(s.ask("execute as @e[type=!player] run data get entity @s")):
            if row.get("Tags"):
                found[row["Tags"][0]] = tree(row)
        return found

    def meet(hull, all_kinds, build):
        for _ in range(2):
            s.setup("?kill @e[type=!player]")
            s.step(21)
        s.setup("?fill -16 -60 -16 111 -58 111 air", "?fill -16 -61 -16 111 -61 111 stone")
        for i, kind in enumerate(all_kinds):
            x, z = 8 * (i % 11), 8 * (i // 11)
            build(i, kind, x, z)
        before = census()
        s.step(12)
        after = census()
        viewer.rows()
        return {kind: [before.get(f"k{i}"), after.get(f"k{i}"), after.get(f"h{i}")] for i, kind in enumerate(all_kinds)}

    def cart(i, kind, x, z):
        s.setup(f"fill {x} -60 {z} {x + 5} -60 {z} rail[shape=east_west]",
                f"?summon {kind} {x + 3}.5 -60 {z}.5 {{NoAI:1b,Silent:1b,Tags:[k{i}]{',' + STILL[kind] if kind in STILL else ''}}}",
                f"summon minecart {x}.5 -59.9375 {z}.5 {{Motion:[.39d,0d,0d],Tags:[h{i}]}}")

    def boat(i, kind, x, z):
        s.setup(f"?summon {kind} {x + 1}.5 -60 {z}.5 {{NoAI:1b,Silent:1b,Tags:[k{i}]{',' + STILL[kind] if kind in STILL else ''}}}",
                f"summon oak_boat {x + .5 + .2} -60 {z}.5 {{Tags:[h{i}]}}")
    context.case("a cart rolls into every kind", lambda: meet("minecart", kinds, cart))
    context.case("a boat lies beside every kind", lambda: meet("oak_boat", kinds, boat))

    def loaded(hull, carrier, rider):
        def build(i, kind, x, z):
            data = f"Passengers:[{{id:{rider},NoAI:1b,Tags:[r{i}]}}]"
            s.setup(f"fill {x} -60 {z} {x + 5} -60 {z} rail[shape=east_west]" if hull == "minecart" else "time query gametime",
                    f"summon {carrier} {x + (3.5 if hull == 'minecart' else 1.5)} -60 {z}.5 {{NoAI:1b,Tags:[k{i}],{data}}}",
                    f"summon {hull} {x + (.5 if hull == 'minecart' else .7)} -59.9375 {z}.5 {{Motion:[{'.39' if hull == 'minecart' else '0'}d,0d,0d],Tags:[h{i}]}}")
        result = meet(hull, [carrier], build)
        return [result, samples(s, 4, lambda t: census())]
    for hull in ("minecart", "oak_boat"):
        for carrier, rider in (("pig", "chicken"), ("oak_boat", "cow"), ("oak_boat", "villager"), ("chicken", "zombie"), ("armor_stand", "pig")):
            context.case(f"{hull} meets a {carrier} with a {rider}", lambda: loaded(hull, carrier, rider))
