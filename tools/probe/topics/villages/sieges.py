# SPDX-License-Identifier: AGPL-3.0-only
"""Mark the first tick each Overworld zombie appears. A regular three-tick train is a
candidate siege. Compare continuations after restart with an uninterrupted train and
with the daytime control. Do not label ordinary spawns as a siege, or infer invisible
failed attempts from the number of bodies. The elevated creepers fill the ordinary
monster cap. Seed 499, 120 crossings of midnight and up to three restarts after an
observed train starts. Both game clocks include any free ticks while reopening.
"""
from probekit.merchants import resident
from probekit.scenes import Scene, bed, check, entity, history, journal, restart


def prepare(context):
    journal(context, {"first": ("@e[type=zombie,distance=0..,limit=1]", "UUID Pos")}, [
        "execute store result storage scene:now state.count int 1 run execute if entity @e[type=zombie,distance=0..]",
        "execute as @e[type=zombie,distance=0..,tag=!old] run data modify storage scene:now state.new append from entity @s Pos",
        "tag @e[type=zombie,distance=0..,tag=!old] add old"])


def run(context):
    server = context.server
    stage = Scene(context, "alice", "bob", "eve")
    stage.setup("time set 6000", "execute in the_nether run forceload add 0 0", "execute in the_end run forceload add 100 0")
    server.step(30)
    stage.setup("gamemode creative alice", "gamemode creative bob", "gamemode creative eve",
                "tp alice 8.5 -60 8.5", "execute in the_nether run tp bob 5.5 100 5.5",
                "execute in the_end run tp eve 100.5 60 0.5", "fill 0 -51 0 15 -51 4 glass")
    for client in stage.players.values():
        client.look(0, 0)
    for x in range(16):
        stage.setup(*(f"summon creeper {x+.5} -50 {z+.5} {{NoAI:1b}}" for z in range(5)))
    residents = []
    for x, z in ((10, 8), (-20, 8), (36, 8), (8, -20), (8, 36)):
        stage.setup(f"fill {x-1} -60 {z-1} {x+1} -57 {z+2} stone hollow", *bed(x, z))
        residents.append(stage.summon("villager", x+.5, -59, z+.5, "Invulnerable:1b," + resident("none")))
    server.step(500)
    context.case("claims", lambda: [entity(server, who, "Brain Pos") for who in residents])
    server.rules(mob_spawning=True)
    restarts = 0

    def night(attempt):
        nonlocal restarts
        server.rules(daylight_cycle=False)
        stage.setup("time set 6000", "?kill @e[type=zombie,distance=0..]", "?kill @e[type=item,distance=0..]")
        server.step(30)
        control = check(server, "entity @e[type=zombie,distance=0..]")
        stage.setup("time set 17990")
        server.rules(daylight_cycle=True)
        result = {"day": control, "start": history(server, 25)}
        if attempt and restarts < 3 and any(r.get("count", 0) >= 3 for r in result["start"]):
            restarts += 1
            result["restart"] = restart(stage)
        result["later"] = history(server, 65)
        return result

    for i in range(120):
        context.case(f"midnight {i}", lambda: night(i % 2 == 0))
