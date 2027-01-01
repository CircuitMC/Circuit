# SPDX-License-Identifier: AGPL-3.0-only
"""A zombie deals the fatal blow. Count transformations separately from bodies still present
a tick later, especially on Peaceful. Compare UUIDs, tags, gear, age, food, effects, gossip and
recipes across each replacement. A second cure tests cumulative discounts. The apple starts
the real clock. The tick log stores game time plus remaining conversion time whenever this
sum changes, so every acceleration can be recovered without storing thousands of equal deltas.
Seed 443, 32 bites per age and difficulty, eight natural cures per layout, four per interruption,
game mode comparison and second cure. A lost patient is a result, not a completed cure.
"""
from probekit import ProbeError
from probekit.merchants import SALE, resident
from probekit.scenes import BODY, MENU, Scene, bed, check, entity, hall, handle, history, journal, player_slots, unload
from probekit.stage import trackers

PATIENT = "@e[type=zombie_villager,limit=1]"
CURED = "@e[type=villager,limit=1]"
STATE = ("UUID Tags Age IsBaby Pos Health VillagerData Xp Offers Gossips FoodLevel Inventory Brain active_effects "
         "HandItems ArmorItems equipment ConversionTime ConversionPlayer CanPickUpLoot PersistenceRequired")


def prepare(context):
    context.server.pack("stage", trackers(cured=("cured_zombie_villager", {})))
    journal(context, {"patient": (PATIENT, "UUID"), "villager": (CURED, "UUID")},
            ["execute store result score #now scene run time query gametime",
             f"execute store result score #left scene run data get entity {PATIENT} ConversionTime",
             "scoreboard players operation #left scene += #now scene",
             f"execute if entity {PATIENT} store result storage scene:now state.end int 1 run scoreboard players get #left scene"])


def run(context):
    server = context.server
    stage = Scene(context, "alice", "bob", packets=BODY + MENU)
    customer = ",".join(map(str, stage.uuid("alice")))

    def reset(difficulty, child, mode="survival", layout="empty"):
        stage.clear((3.5, 1.5), (5.5, 1.5))
        hall(server, width=8, depth=8)
        stage.setup(f"?difficulty {difficulty}", "time set 3000", f"gamemode {mode} alice",
                    "gamemode spectator bob", "setblock 3 -60 4 lectern")
        if "bars" in layout:
            stage.setup("fill 1 -60 5 7 -59 5 iron_bars")
        if "beds" in layout:
            for x in (1, 3, 5, 7):
                stage.setup(*bed(x, 6))
        # Keep the patient in reach without disabling its cure clock.
        stage.setup("fill 2 -60 2 4 -60 3 oak_fence", "setblock 3 -60 3 air")
        data = (f'Tags:["marked"],Age:{-12000 if child else 0},PersistenceRequired:1b,FoodLevel:5b,Xp:70,'
                f'Inventory:[{{id:"minecraft:bread",count:2}}],Offers:{{Recipes:[{SALE}]}},'
                f'Gossips:[{{Target:[I;{customer}],Type:"minor_negative",Value:30}}],' + resident("librarian", "taiga", 3))
        who = stage.summon("villager", 3.5, -60, 3.5, data)
        stage.setup(f"item replace entity {who} armor.head with iron_helmet")
        server.step(2)
        stage.take()
        return who

    def bite(who):
        before = entity(server, who, STATE)
        attacker = stage.summon("zombie", 5.5, -60, 3.5, "NoAI:1b")
        stage.setup(f"damage {who} 100 minecraft:mob_attack by {attacker}", f"?kill {attacker}")
        immediate = entity(server, PATIENT, STATE)
        server.step()
        return {"before": before, "immediate": immediate, "after": entity(server, PATIENT, STATE), "view": stage.take()}

    def cure(result, action):
        if not result["after"]:
            return result
        patient = handle(result["after"]["UUID"])
        stage.setup(f"effect give {patient} weakness 60 0 true")
        stage.hold("alice", "golden_apple 2")
        server.step(2)
        stage.interact("alice", patient)
        server.step()
        started = entity(server, patient, STATE)
        result.update(started=started, hand=player_slots(server), view_at_start=stage.take())
        if not started or started.get("ConversionTime", -1) <= 0:
            raise ProbeError("no conversion clock after the apple")
        if action in ("peaceful", "unload"):
            result["early"] = history(server, 100)
            if action == "peaceful":
                stage.setup("difficulty peaceful")
            else:
                result["absent"] = unload(stage, 0, 0, [patient], lambda: server.step(200))
                stage.setup("tp alice 3.5 -60 1.5", "tp bob 5.5 -60 1.5")
                result["back"] = entity(server, patient, STATE)
        rows = []
        for _ in range(36):
            if not check(server, "entity " + patient):
                break
            rows += history(server, 200)
        result.update(clock=rows, cured=entity(server, CURED, STATE), end=entity(server, PATIENT, STATE),
                      events=stage.events(), views=stage.take())
        if result["cured"]:
            who = handle(result["cured"]["UUID"])
            stage.setup("?clear alice")
            stage.interact("alice", who)
            result["quote"] = stage.take()
            for name, params in result["quote"].get("alice", []):
                if name == "open_window":
                    stage.players["alice"].close(params["windowId"])
            server.step(2)
            if action == "twice":
                result["again"] = cure(bite(who), "once")
        return result

    for difficulty in ("peaceful", "easy", "normal", "hard"):
        for child in (False, True):
            for i in range(32):
                context.case(f"{difficulty} child {child} bite {i}", lambda: bite(reset(difficulty, child)))
    for layout in ("empty", "bars", "beds", "bars and beds"):
        for i in range(8):
            context.case(f"survival {layout} cure {i}", lambda: cure(bite(reset("hard", False, layout=layout)), "once"))
    for action in ("creative", "peaceful", "twice", "unload", "child"):
        for i in range(4):
            context.case(f"{action} cure {i}", lambda: cure(bite(reset("hard", action == "child",
                         "creative" if action == "creative" else "survival")), action))
