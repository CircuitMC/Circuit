# SPDX-License-Identifier: AGPL-3.0-only
"""The clock advances naturally across dawn. Carry an exhausted first and untouched second
offer over the boundary. Compare both demands and restock clocks at the last work, on return,
at dawn and at the next work. A jump before trading is catch-up demand. A second turn before
work or a fresh limit only after reload distinguishes persisted days from resident timers.
Seed 383, four independent runs per requested count and load treatment. Read actual refill
counts before grouping runs. Failed attempts to restock are retained, never relabelled.
"""
from probekit.merchants import seller
from probekit.scenes import Scene, entity, hall, history, journal, unload

FIELDS = "Offers LastRestock RestocksToday Brain"


def prepare(context):
    journal(context, {"seller": ("@e[type=villager,limit=1]", FIELDS)})


def run(context):
    server = context.server
    stage = Scene(context, "alice")

    def refill(wanted, away):
        stage.clear((.5, .5))
        hall(server, width=4, depth=4)
        stage.setup("time set 3000", "setblock 2 -60 2 lectern")
        who = seller(stage, "villager", ",Xp:5")
        server.step(400)
        exhaust = f"data modify entity {who} Offers.Recipes[0].uses set value 16"
        row = {"start": entity(server, who, FIELDS), "work": []}
        for _ in range(wanted):
            stage.setup("?" + exhaust)
            for _ in range(20):
                changes = history(server, 200)
                row["work"].extend(changes)
                if not changes[-1]["seller"]["Offers"]["Recipes"][0].get("uses", 0):
                    break
        stage.setup("time set 23980", "?" + exhaust)
        row["evening"] = entity(server, who, FIELDS)
        if away:
            row["absent"] = unload(stage, 0, 0, [who], lambda: server.step(100))
            stage.setup("tp alice 0.5 -60 0.5")
        row["before dawn"] = entity(server, who, FIELDS)
        server.rules(daylight_cycle=True)
        try:
            row["next day"] = history(server, 5000, batch=500)
        finally:
            server.rules(daylight_cycle=False)
        return row

    for count in (0, 1, 2):
        for away in (False, True):
            for i in range(4):
                context.case(f"{count} refills unloaded {away} trial {i}", lambda: refill(count, away))
