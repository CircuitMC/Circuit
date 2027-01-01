# SPDX-License-Identifier: AGPL-3.0-only
"""Behind the door at x=8 the way bends back two blocks beside it, so a villager is near the
door again 46 ticks after it opened it. It would close the door after 23 ticks, but for the
second villager that is still on its way through it. Closed by the first one near tick 46: it
kept the door in mind. Left open until the second one closes it on its own account: it
forgot the door at the first attempt. Compare with the ticks in creatures/door_company.
"free" is the control, and "far" is beyond three blocks at the first attempt only.
Seed 557, two trials.
"""
from probekit.corridor import STRONG, Watch, corridor, door
from probekit.scenes import Scene

# Blocks between the two villagers, the bend and the speed of the first one.
LANES = {"free": (0, 10, .5), "near": (2.5, 10, .5), "behind": (3.25, 10, .5), "far": (0, 11, .62)}


def run(context):
    server = context.server
    stage = Scene(context, "alice")
    viewer = stage.players["alice"]
    stage.setup("gamemode spectator alice", "tp alice 8.5 -37 8.5 0 50", "time set 13000")

    def trial():
        stage.setup("?kill @e[type=!player]")
        server.step(21)
        stage.setup("?kill @e[type=!player]")
        lanes = {name: 6*i - 8 for i, name in enumerate(LANES)}
        subjects = {}
        for name, z in lanes.items():
            bend = LANES[name][1]
            corridor(server, z)
            corridor(server, z+2)
            stage.setup(f"?fill -1 -41 {z-1} 1 -37 {z+1} stone", f"fill 0 -40 {z} 1 -38 {z} air", f"fill 8 -40 {z+1} 14 -38 {z+1} stone", f"fill {bend} -40 {z} {bend} -38 {z+2} air",
                        f"fill {bend+1} -40 {z} 14 -38 {z+2} stone", f"setblock 8 -38 {z+2} air",
                        f"setblock 3 -40 {z+2} red_bed[part=foot,facing=west]",
                        f"?setblock 2 -40 {z+2} red_bed[part=head,facing=west]")
            door(server, z)
        server.step(3)
        viewer.rows()
        watch = Watch(context, viewer, every_x=True)
        for name, z in lanes.items():
            gap, _, speed = LANES[name]
            home = f',Brain:{{memories:{{"minecraft:home":{{value:{{pos:[I;2,-40,{z+2}],dimension:"minecraft:overworld"}}}}}}}}'
            subjects[name] = stage.summon("villager", 4.5, -40, z+.5, 'PersistenceRequired:1b,attributes:[{id:"minecraft:movement_speed",base:' +
                                          f"{speed}d}}]" + home)
            if gap:
                subjects[name + " second"] = stage.summon("villager", 4.5-gap, -40, z+.5, STRONG + home)
        for tick in range(1, 141):
            server.step()
            watch.sample(tick, subjects)
        return {"lanes": lanes, "paths": watch.paths, "events": watch.events}

    for n in range(2):
        context.case(f"all lanes trial {n}", trial)
