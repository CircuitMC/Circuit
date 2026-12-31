# SPDX-License-Identifier: AGPL-3.0-only
"""One creature of each kind in a cell of its own, whose block is then replaced. The value of a kind lists what
happened to it: it lost health, burns, or carries frost. Ground creatures stand still without a mind; on a magma
block they need one, because only a creature that moves by itself steps on its floor. Where a case asks for amounts,
the loss of health is recorded too."""
import re

SPACE = 10
ROW = 10


def run(context):
    server = context.server
    server.setup("time set midnight")
    kinds = context.data["defaults"]["kinds"]
    cells = {kind: (index % ROW * SPACE, index // ROW * SPACE) for index, kind in enumerate(kinds)}

    def one(case):
        server.setup("?kill @e[type=!player]")
        server.step(2)
        server.setup("?kill @e[type=!player]")
        server.step(1)
        wall = "air" if case.get("open") else "glass"
        reach = 2 if case.get("walks") else 0
        for x, z in cells.values():
            server.setup(f"fill {x - 3} -60 {z - 3} {x + 3} -55 {z + 3} air",
                         f"fill {x - 3} -61 {z - 3} {x + 3} -61 {z + 3} {case['under']}")
            if reach:
                server.setup(f"fill {x - 3} -60 {z - 3} {x + 3} -57 {z + 3} glass hollow",
                             f"fill {x - 2} -60 {z - 2} {x + 2} -57 {z + 2} air")
            else:
                server.setup(f"fill {x - 1} -60 {z - 1} {x + 1} -60 {z + 1} {wall}", f"?setblock {x} -60 {z} air")
        mind = "" if reach else "NoAI:1b,"
        server.answers([f"summon {kind} {x}.5 -60 {z}.5 {{{mind}PersistenceRequired:1b,Size:3,Tags:[\"v_{kind}\"]}}"
                        for kind, (x, z) in cells.items()])

        def read(field):
            found = {}
            answers = server.answers([f"data get entity @e[tag=v_{kind},limit=1] {field}" for kind in kinds], asking=True)
            for kind, lines in zip(kinds, answers):
                match = re.search(r"data: (-?[\d.]+)", " ".join(lines))
                found[kind] = float(match.group(1)) if match else None
            return found

        server.step(1)   # some versions give a slime its health only in its first tick
        before = read("Health")
        if case["block"] != "air":
            server.setup(*(f"setblock {x} -60 {z} {case['block']}" for x, z in cells.values()))
        if case.get("bolt"):
            server.setup(*(f"summon lightning_bolt {x}.5 -60 {z}.5" for x, z in cells.values()))
            # Bolts set fire to blocks, which must not count.
            server.step(3)
            server.setup(*(f"?fill {x - 3} -60 {z - 3} {x + 3} -58 {z + 3} air replace fire" for x, z in cells.values()))
        else:
            server.step(case["ticks"])
        after, fire, frost = read("Health"), read("Fire"), read("TicksFrozen")
        result = {}
        for kind in kinds:
            if before[kind] is None:
                result[kind] = "not summoned"
            elif after[kind] is None:
                result[kind] = "gone"
            else:
                marks = {"hurt": after[kind] < before[kind], "burning": (fire[kind] or 0) > 0, "frost": (frost[kind] or 0) > 0}
                if case.get("amounts") and marks["hurt"]:
                    marks[f"by {before[kind] - after[kind]:g}"] = True
                result[kind] = " ".join(mark for mark, seen in marks.items() if seen) or "unharmed"
        return result

    for case in ({**context.data["defaults"], **case} for case in context.data["cases"]):
        context.case(case["name"], lambda: one(case))
