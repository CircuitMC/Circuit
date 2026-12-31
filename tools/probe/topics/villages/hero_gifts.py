# SPDX-License-Identifier: AGPL-3.0-only
"""A hero of the village stands in a closed hall with one villager. A data pack function logs every new item before it
moves, with the villager and the player of that tick. The waits between gifts are random, and so is what is given."""
from probekit import snbt
from probekit.stage import FLOOR, Stage

LOG = "gifts:log"
PROFESSIONS = ("none", "nitwit", "armorer", "butcher", "cartographer", "cleric", "farmer", "fisherman", "fletcher", "leatherworker",
               "librarian", "mason", "shepherd", "toolsmith", "weaponsmith")


def prepare(context):
    context.server.pack("gifts", {
        "function_tag:minecraft/tick.json": {"values": ["gifts:tick"]},
        "function:gifts/tick.mcfunction": "execute as @e[type=item,tag=!seen] run function gifts:found\n"
                                               "execute if score #trace gifts matches 1 as @e[type=villager] run function gifts:walk\n",
        "function:gifts/walk.mcfunction": "\n".join([
            f"data modify storage {LOG} w append value {{}}",
            f"execute store result storage {LOG} w[-1].t int 1 run time query gametime",
            f"data modify storage {LOG} w[-1].pos set from entity @s Pos",
            f"data modify storage {LOG} w[-1].view set from entity @s Rotation"]) + "\n",
        "function:gifts/found.mcfunction": "\n".join([
            "tag @s add seen",
            f"data modify storage {LOG} e append value {{}}",
            f"execute store result storage {LOG} e[-1].t int 1 run time query gametime",
            *(f"data modify storage {LOG} e[-1].{key} set from entity @s {path}" for key, path in
              (("item", "Item"), ("pos", "Pos"), ("motion", "Motion"), ("delay", "PickupDelay"), ("age", "Age"), ("thrower", "Thrower"))),
            f"data modify storage {LOG} e[-1].villager set from entity @e[type=villager,limit=1] Pos",
            f"data modify storage {LOG} e[-1].view set from entity @e[type=villager,limit=1] Rotation",
            f"data modify storage {LOG} e[-1].id set from entity @e[type=villager,limit=1] UUID",
            f"data modify storage {LOG} e[-1].hero set from entity @a[name=alice,limit=1] Pos"]) + "\n"})


def run(context):
    server = context.server
    stage = Stage(context, "alice")
    server.setup("tick rate 100", "scoreboard objectives add gifts dummy")

    def hall(profession="none", child=False, time=6000, level=0, hero=(0.5, 2.5), villager=(2.5, 2.5), wide=3, wall=None, gifts=2,
             patience=16000, extra="", effect=True, before=0, build=(), mode=None, trace=0):
        """`before`: ticks the villager lives before the effect; `trace`: ticks to follow it from 595 ticks on."""
        stage.clear((0, 0), radius=15)
        stage.setup(f"time set {time}", f"fill -1 {FLOOR - 1} -1 {wide} {FLOOR + 3} 5 stone", f"fill 0 {FLOOR} 0 {wide - 1} {FLOOR + 2} 4 air",
                    f"tp alice {hero[0]} {FLOOR} {hero[1]} -90 0", f"?data remove storage {LOG} e")
        if wall:
            stage.setup(f"fill 1 {FLOOR} 0 1 {FLOOR + 2} 4 {wall}")
        age = "Age:-1000000," if child else ""
        who = stage.summon("villager", villager[0], FLOOR, villager[1],
                           f'{age}{extra}Xp:20,VillagerData:{{profession:"minecraft:{profession}",level:2,type:"minecraft:plains"}}')
        stage.setup(*build)
        if mode:
            stage.setup(f"gamemode {mode} alice")
        server.step(5)
        if before:
            server.sprint(before)
        if effect:
            stage.setup(f"effect give alice hero_of_the_village infinite {level} true")
        begin = server.game_time()
        found = []
        waited = 0
        path = []
        if trace:
            server.sprint(595)
            stage.setup("scoreboard players set #trace gifts 1")
            server.step(trace)
            stage.setup("scoreboard players set #trace gifts 0")
            path = [[one["t"] - begin, *(round(n, 4) for n in one["pos"]), *(round(n, 2) for n in one["view"])]
                    for one in map(snbt.answer, server.answers([f"data get storage {LOG} w[{i}]" for i in range(trace)]))]   # long lists are cut
            stage.setup(f"data remove storage {LOG} w")
            found = snbt.answer(server.ask(f"data get storage {LOG} e"), [])
        while len(found) < gifts and waited < patience:
            server.sprint(400)
            waited += 400
            found = snbt.answer(server.ask(f"data get storage {LOG} e"), [])
            stage.setup("?kill @e[type=item]")
        short = lambda numbers: [round(number, 4) for number in numbers]
        result = [{"ticks": one["t"] - begin, "item": one["item"], "motion": short(one["motion"]), "delay": one["delay"], "age": one["age"],
                   "from the villager": short(a - b for a, b in zip(one["pos"], one["villager"])), "villager": short(one["villager"]),
                   "hero": short(one["hero"]), "view": short(one["view"]),
                   "thrown by": "nobody" if "thrower" not in one else "the villager" if one["thrower"] == one["id"] else "someone"}
                  for one in found]
        return {"gifts": result, "waited": waited if len(found) < gifts else None, **({"path": path} if trace else {})}

    for run_ in (1, 2):
        context.case(f"unemployed, run {run_}", lambda: hall(gifts=3))
    context.case("no effect", lambda: hall(effect=False, patience=8000, gifts=1))
    for level in (1, 4):
        context.case(f"unemployed, level {level + 1}", lambda: hall(level=level, gifts=3))
    context.case("child", lambda: hall(child=True, gifts=3))
    context.case("child of a butcher", lambda: hall("butcher", child=True, gifts=2))
    for profession in PROFESSIONS[1:]:
        context.case(profession, lambda: hall(profession, gifts=2))
    for time in (0, 2500, 9000, 11000, 13000):
        context.case(f"unemployed at {time}", lambda: hall(time=time, gifts=1))
        context.case(f"farmer at {time}", lambda: hall("farmer", time=time, gifts=1))
    # How near the villager comes before it throws, and whether it must see or reach the hero.
    context.case("hero ten blocks away", lambda: hall(wide=14, hero=(0.5, 2.5), villager=(11.5, 2.5), gifts=2))
    for wall in ("glass", "stone", "oak_fence"):
        context.case(f"hero behind {wall}", lambda: hall(wide=5, wall=wall, villager=(2.5, 2.5), gifts=1, patience=10000))
    for distance in (2, 4, 6, 8, 10, 14):
        # A fence one block high can be seen over and not climbed.
        context.case(f"hero {distance} blocks away behind a low fence", lambda: hall(
            wide=distance + 3, villager=(distance + .5, 2.5), gifts=1, patience=10000,
            build=[f"fill 1 {FLOOR} 0 1 {FLOOR} 4 oak_fence"], trace=60))
    for distance in (8, 14):
        context.case(f"on the way to a hero {distance} blocks away", lambda: hall(wide=distance + 3, villager=(distance + .5, 2.5), gifts=1, trace=200))
    for distance in (7, 9):
        context.case(f"in a corridor to a hero {distance} blocks away", lambda: hall(wide=distance + 2, villager=(distance + .5, 2.5), gifts=1, trace=120, build=[
            f"fill 0 {FLOOR} 0 {distance + 1} {FLOOR + 2} 1 stone", f"fill 0 {FLOOR} 3 {distance + 1} {FLOOR + 2} 4 stone"]))
    context.case("hero two blocks higher", lambda: hall(wide=5, villager=(3.5, 2.5), gifts=2, build=[
        f"fill 0 {FLOOR} 2 0 {FLOOR + 1} 2 stone", f"tp alice 0.5 {FLOOR + 2} 2.5"]))
    for before in (300, 3000):
        context.case(f"effect after {before} ticks", lambda: hall(before=before, gifts=2))

    def interrupted(how, after_gift, wait=300, away=1000):
        """The hero is gone or nobody is near for a while, after `wait` ticks with the effect or after the first gift.
        Ticks of the next gift count from the hero's return."""
        stage.clear((0, 0), radius=15)
        stage.setup("time set 2500", f"fill -1 {FLOOR - 1} -1 3 {FLOOR + 3} 5 stone", f"fill 0 {FLOOR} 0 2 {FLOOR + 2} 4 air",
                    f"tp alice 0.5 {FLOOR} 2.5 -90 0", f"?data remove storage {LOG} e")
        stage.summon("villager", 2.5, FLOOR, 2.5, 'PersistenceRequired:1b,VillagerData:{profession:"minecraft:none",level:2,type:"minecraft:plains"}')
        server.step(5)
        stage.setup("effect give alice hero_of_the_village infinite 0 true")
        gifts = lambda: snbt.answer(server.ask(f"data get storage {LOG} e"), [])
        if after_gift:
            for _ in range(70):
                server.step(10)
                if gifts():
                    break
            else:
                return "no first gift"
        else:
            server.step(wait)
        stage.setup("?kill @e[type=item]")
        before = len(gifts())
        if how == "effect":
            stage.setup("effect clear alice hero_of_the_village")
            server.step(away)
            stage.setup("effect give alice hero_of_the_village infinite 0 true")
        else:
            stage.setup("forceload remove all", "forceload add 1600 1600", f"tp alice 1600.5 {FLOOR} 1600.5")
            for _ in range(40):
                server.step(20)
                if "failed" in " ".join(server.ask(f"execute if loaded 0 {FLOOR} 0")):
                    break
            else:
                return "the column stays loaded"
            server.step(20)
            stage.setup("forceload remove all")
            server.load(-16, -16, 31, 31)
            stage.setup(f"tp alice 0.5 {FLOOR} 2.5 -90 0")
            for _ in range(20):
                server.step(1)
                if "Test passed" in " ".join(server.ask("execute if entity @e[type=villager]")):
                    break
        begin = server.game_time()
        for _ in range(17):
            server.step(400)
            if len(found := gifts()) > before:
                return found[before]["t"] - begin
        return None
    for run_ in range(1, 4):
        context.case(f"effect away for 1000 ticks after 300, run {run_}", lambda: interrupted("effect", False))
        context.case(f"effect away for 1000 ticks after a gift, run {run_}", lambda: interrupted("effect", True))
        context.case(f"column away after 300 ticks, run {run_}", lambda: interrupted("column", False))
        context.case(f"column away after a gift, run {run_}", lambda: interrupted("column", True))
    context.case("creative hero", lambda: hall(mode="creative", gifts=1))
    context.case("spectating hero", lambda: hall(mode="spectator", gifts=1, patience=8000))
    context.case("hero behind glass, the villager does not think", lambda: hall(wide=5, wall="glass", extra="NoAI:1b,", gifts=1, patience=8000))
