# SPDX-License-Identifier: AGPL-3.0-only
"""Keep the screen open 60 ticks per sale, close for 60 and reopen. A level change before
closing runs on an open screen, a fixed delay from close defers promotion. Compare quoted prices
with consumed inputs and changes of Xp and Gossips. A cured customer's actual memories distinguish
cure-specific pricing from a reputation discount. The 65 XP sale crosses one threshold per round
under Circuit's rules. Seed 379, one complete ladder at every workstation per price treatment.
Random additional offers are recorded for context. Use the stock samples for their frequencies.
"""
import uuid

from probekit import ProbeError
from probekit.merchants import OTHER, SALE, STATIONS, open_window, resident, seller
from probekit.scenes import MENU, Scene, entity, history, journal, player_slots, value


def prepare(context):
    journal(context, {"seller": ("@e[type=villager,limit=1]", "VillagerData Xp Gossips LastRestock RestocksToday")})


def run(context):
    server = context.server
    stage = Scene(context, "alice", packets=MENU)
    alice = stage.players["alice"]
    customer = ",".join(map(str, stage.uuid("alice")))

    def cure(job):
        data = f'{resident(job)},Offers:{{Recipes:[{SALE},{OTHER}]}},Xp:1,active_effects:[{{id:"minecraft:weakness",duration:900}}]'
        patient = stage.summon("zombie_villager", .5, -60, 2.5, data)
        stage.hold("alice", "golden_apple")
        server.step(2)
        stage.interact("alice", patient)
        server.step()
        if (value(server.ask(f"data get entity {patient} ConversionTime")) or 0) <= 0:
            raise ProbeError("the apple did not start a cure")
        stage.setup(f"data modify entity {patient} ConversionTime set value 5")
        server.step(12)
        who = value(server.ask("data get entity @e[type=villager,limit=1] UUID"))
        if not who:
            raise ProbeError("no cured seller")
        return str(uuid.UUID(bytes=b"".join(n.to_bytes(4, "big", signed=True) for n in who)))

    def ladder(job, treatment):
        stage.clear((.5, .5))
        stage.setup("time set 3000", "fill -1 -60 1 1 -58 3 stone", "fill 0 -60 2 0 -59 2 air",
                    "setblock 0 -59 1 air", f"setblock 0 -60 3 {STATIONS[job]}",
                    "xp set alice 0 levels", "xp set alice 0 points")
        if treatment == "cured":
            who = cure(job)
        else:
            extra = ""
            if isinstance(treatment, int):
                stage.setup(f"effect give alice hero_of_the_village infinite {treatment-1} true")
            elif treatment != "plain":
                extra = f',Gossips:[{{Target:[I;{customer}],Type:"{treatment}",Value:20}}]'
            who = seller(stage, "villager", extra, job)
        server.step(40)
        steps = []

        def state():
            return {"seller": entity(server, who, "VillagerData Xp Gossips Brain"), "inventory": player_slots(server),
                    "sale": value(server.ask(f"data get entity {who} Offers.Recipes[0]")), "heard": stage.take()}

        for _ in range(4):
            stage.setup("?clear alice", "item replace entity alice hotbar.0 with emerald 64",
                        "item replace entity alice hotbar.1 with book 2")
            server.step()
            step = {"before": state()}
            window, step["open"] = open_window(stage, who)
            alice.send("select_trade", slot=0)
            step["selected"] = state()
            alice.click(window, 2)
            step["paid"] = state()
            step["while open"] = history(server, 60)
            step["before close"] = state()
            alice.close(window)
            step["closed"] = state()
            step["after close"] = history(server, 60)
            steps.append(step)
        window, again = open_window(stage, who)
        alice.close(window)
        return {"rounds": steps, "final": again, "after": state()}

    for job in STATIONS:
        for treatment in ("plain", "major_positive", "major_negative", 1, 2, 3, 4, 5, "cured"):
            context.case(f"{job} {treatment}", lambda: ladder(job, treatment))
