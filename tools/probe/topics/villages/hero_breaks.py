# SPDX-License-Identifier: AGPL-3.0-only
"""When a villager that owes a hero a gift keeps its countdown: the column leaves and comes back, another player stands
nearer, the hero is far, or the villager has a workstation. A gift is a new item; its game time is logged."""
from probekit import snbt
from probekit.stage import FLOOR, Stage

LOG = "gifts:log"


def prepare(context):
    context.server.pack("gifts", {
        "function_tag:minecraft/tick.json": {"values": ["gifts:tick"]},
        "function:gifts/tick.mcfunction": "execute as @e[type=item,tag=!seen] run function gifts:found\n",
        "function:gifts/found.mcfunction": "\n".join([
            "tag @s add seen",
            f"data modify storage {LOG} e append value {{}}",
            f"execute store result storage {LOG} e[-1].t int 1 run time query gametime",
            f"data modify storage {LOG} e[-1].motion set from entity @s Motion"]) + "\n"})


def run(context):
    server = context.server
    stage = Stage(context, "alice", "bob")
    server.setup("gamerule spawnChunkRadius 0", "tick rate 200")
    gifts = lambda: snbt.answer(server.ask(f"data get storage {LOG} e"), [])

    def hall(wide=3, time=2500, profession="none", villager=2.5, build=(), extra=""):
        stage.clear((0, 0), (40, 40), radius=30)
        stage.setup(f"time set {time}", f"fill -1 {FLOOR - 1} -1 {wide} {FLOOR + 3} 5 stone", f"fill 0 {FLOOR} 0 {wide - 1} {FLOOR + 2} 4 air",
                    f"tp alice 0.5 {FLOOR} 2.5 -90 0", f"tp bob 40.5 {FLOOR} 40.5", f"?data remove storage {LOG} e", *build)
        stage.summon("villager", villager, FLOOR, 2.5, f'{extra}Xp:20,VillagerData:{{profession:"minecraft:{profession}",level:2,type:"minecraft:plains"}}')
        server.step(5)
        stage.setup("effect give alice hero_of_the_village infinite 0 true")
        return server.game_time()

    def until(count, begin, patience):
        for _ in range(patience // 200):
            server.step(200)
            if len(found := gifts()) >= count:
                return found[count - 1]["t"] - begin
        return None

    def column(after_gift):
        begin = hall()
        if after_gift:
            if until(1, begin, 800) is None:
                return "no first gift"
        else:
            server.step(300)
        stage.setup("?kill @e[type=item]")
        before = len(gifts())
        stage.setup("forceload remove all", "forceload add 1600 1600", f"tp bob 1602.5 {FLOOR} 1602.5", f"tp alice 1600.5 {FLOOR} 1600.5")
        # The columns around a player follow the player's next own move, not the command.
        server.step(1)
        for client in stage.players.values():
            client.look(0, 0)
        for _ in range(60):
            server.step(20)
            if "failed" in " ".join(server.ask(f"execute if loaded 0 {FLOOR} 0")):
                break
        else:
            return "the column stays loaded"
        server.step(20)
        stage.setup("forceload remove all")
        server.load(-16, -16, 47, 47)
        stage.setup(f"tp alice 0.5 {FLOOR} 2.5 -90 0")
        server.step(1)
        stage.players["alice"].look(-90, 0)
        for _ in range(40):
            server.step(1)
            if "Test passed" in " ".join(server.ask("execute if entity @e[type=villager]")):
                break
        return until(before + 1, server.game_time(), 7000)

    for run_ in range(1, 4):
        context.case(f"column away after 300 ticks, run {run_}", lambda: column(False))
        context.case(f"column away after a gift, run {run_}", lambda: column(True))

    def nearer(effect, move_after=None):
        """bob stands next to the villager, alice is the hero at the other end."""
        begin = hall(wide=8, villager=6.5, extra="", build=[f"fill 4 {FLOOR} 0 4 {FLOOR} 4 oak_fence"])
        if effect:
            stage.setup("effect give bob hero_of_the_village infinite 0 true")
        stage.setup(f"tp bob 5.5 {FLOOR} 2.5 90 0")
        found = until(1, begin, 3000)
        motion = gifts()
        return {"ticks": found, "motion": [round(n, 4) for n in motion[0]["motion"]] if motion else None}
    context.case("another player stands nearer", lambda: nearer(False))
    context.case("another hero stands nearer", lambda: nearer(True))

    for distance in (12, 14, 15, 16, 17, 18, 20, 24):
        # Held in a cell of fences one block wide, the villager can only wait: a gift needs the hero near at last.
        def far():
            begin = hall(wide=distance + 3, villager=distance + .5, build=[
                f"fill {distance - 1} {FLOOR} 1 {distance + 1} {FLOOR} 3 oak_fence", f"setblock {distance} {FLOOR} 2 air"])
            server.step(900)
            early = len(gifts())
            stage.setup(f"tp alice {distance - 2.5} {FLOOR} 2.5 -90 0")
            start = server.game_time()
            return {"early": early, "after coming near": until(early + 1, start, 1000)}
        context.case(f"a hero {distance} blocks away for 900 ticks", far)

    # The countdown ends about 625 ticks after the effect, and the villager wants to come nearer but cannot.
    for ticks in (640, 660, 680, 700, 720, 740, 760, 800, 900):
        def out_of_reach():
            begin = hall(wide=13, villager=10.5, build=[f"fill 9 {FLOOR} 1 11 {FLOOR} 3 oak_fence", f"setblock 10 {FLOOR} 2 air"])
            server.step(ticks)
            early = len(gifts())
            stage.setup(f"tp alice 7.5 {FLOOR} 2.5 -90 0")
            return {"early": early, "after coming near": until(early + 1, server.game_time(), 7000)}
        context.case(f"a hero 10 blocks away comes near after {ticks} ticks", out_of_reach)

    for time in (2500, 6000, 9500):
        context.case(f"farmer at a composter at {time}", lambda: until(1, hall(wide=6, time=time, profession="farmer", villager=3.5, build=[
            f"setblock 4 {FLOOR} 2 composter"]), 3000))
