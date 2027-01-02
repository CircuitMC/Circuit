# SPDX-License-Identifier: AGPL-3.0-only
"""The small ones that a slime leaves keep its tags, its name and its flags. The data of a body names those on it, with
theirs in turn. An interaction of the usual size seats at its foot, as if it had none.
"""
from probekit.film import Film

KEPT = "Size", "Tags", "CustomName", "NoAI", "PersistenceRequired"
TOWERS = {
    "a cow on a pig": ("pig", "cow"), "a pig on a cow on a zombie": ("zombie", "cow", "pig"), "a cow on a stand": ("armor_stand", "cow"),
    "a stand on a cow in a cart": ("minecart", "cow", "armor_stand"), "a slime on a display": ("item_display", "slime"),
    "a cart on a boat": ("oak_boat", "minecart"), "a pig on a phantom": ("phantom", "pig"),
}

AREAS = {"plain": "", "the usual height": "height:1f,", "the usual size": "width:1f,height:1f,", "wide": "width:2f,", "low": "height:0.5f,", "high": "height:2f,"}


def prepare(context):
    context.film = Film(context.server, "@e[tag=part]")


def run(context):
    s, film = context.server, context.film

    def clear():
        for ticks in (21, 2):
            s.setup("?kill @e[type=!player]")
            s.step(ticks)

    def split(kind):
        clear()
        s.setup(f'summon {kind} 2.5 -60 2.5 {{Size:3,NoAI:1b,PersistenceRequired:1b,CustomName:"Blob",Tags:[part,low]}}')
        s.step(2)
        kept = lambda rows: sorted({str({key: row.get(key) for key in KEPT}) for row in rows if row["Health"] > 0})
        return film.record(24, kept, ["kill @e[tag=low]"])[-1][1]

    def tower(kinds):
        clear()
        for i, kind in enumerate(kinds):
            s.setup(f"summon {kind} 2.5 {-60 + 3 * i} 2.5 {{NoAI:1b,Tags:[part,p{i}]}}")
        s.step(2)
        for i in reversed(range(1, len(kinds))):
            s.setup(f"ride @e[tag=p{i},limit=1] mount @e[tag=p{i - 1},limit=1]")
        s.step(2)
        own = lambda row: [row.get("id"), min(row["Tags"]), [own(rider) for rider in row.get("Passengers", ())]]
        return film.record(1, lambda rows: sorted(own({**row, "id": None}) for row in rows))[0][1]

    for kind in ("slime", "magma_cube"):
        context.case(f"a split {kind}", lambda: split(kind))
    for name, kinds in TOWERS.items():
        context.case(name, lambda: tower(kinds))

    def area(data, later):
        clear()
        s.setup(f"summon interaction 2.5 -60 2.5 {{{data}Tags:[part,p0]}}", "summon pig 2.5 -58 2.5 {NoAI:1b,Tags:[part,p1]}")
        s.step(2)
        s.setup("ride @e[tag=p1,limit=1] mount @e[tag=p0,limit=1]")
        places = lambda rows: sorted([min(row["Tags"]), row["Pos"][1]] for row in rows)
        return [film.record(2, places, [f"data modify entity @e[tag=p0,limit=1] {change}"] if change else ())[-1][1] for change in (None, *later)]

    for name, data in AREAS.items():
        context.case(f"on an interaction, {name}", lambda: area(data, ()))
    context.case("on an interaction that grows and shrinks", lambda: area("", ("height set value 2f", "height set value 1f", "width set value 3f", "width set value 1f")))
