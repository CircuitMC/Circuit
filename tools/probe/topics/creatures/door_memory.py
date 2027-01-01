# SPDX-License-Identifier: AGPL-3.0-only
"""Behind the door at x=8 the way bends back two blocks beside it, so a villager is near the
door again 46 ticks after it opened it. It could close the door after 23 ticks, but for the
company that stands in it until tick 30. Closed near tick 46: it kept the door in mind.
Left open: it forgot the door at the first attempt. "free" has no company and is the
control, "stays" keeps it, "fast" is further on at each attempt. Seed 557, two trials.
"""
from probekit.corridor import STRONG, Watch, corridor, door
from probekit.scenes import Scene, check

LANES = ("free", "leaves", "stays", "fast")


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
        subjects, company = {}, {}
        for name, z in lanes.items():
            corridor(server, z)
            corridor(server, z+2)
            stage.setup(f"fill 8 -40 {z+1} 14 -38 {z+1} stone", f"fill 10 -40 {z} 10 -38 {z+2} air",
                        f"fill 11 -40 {z} 14 -38 {z+2} stone", f"setblock 8 -38 {z+2} air",
                        f"setblock 3 -40 {z+2} red_bed[part=foot,facing=west]",
                        f"?setblock 2 -40 {z+2} red_bed[part=head,facing=west]")
            door(server, z)
        server.step(3)
        viewer.rows()
        watch = Watch(context, viewer, every_x=True)
        for name, z in lanes.items():
            fast = ',attributes:[{id:"minecraft:movement_speed",base:0.7d}]'
            subjects[name] = stage.summon("villager", 4.5, -40, z+.5,
                ("PersistenceRequired:1b" + fast if name == "fast" else STRONG) +
                f',Brain:{{memories:{{"minecraft:home":{{value:{{pos:[I;2,-40,{z+2}],dimension:"minecraft:overworld"}}}}}}}}')
        opened, done = {}, []
        for tick in range(1, 141):
            server.step()
            watch.sample(tick, subjects)
            for name, z in lanes.items():
                if name not in opened and check(server, f"block 8 -40 {z} oak_door[open=true]"):
                    opened[name] = tick
                if name not in opened:
                    continue
                if name in ("leaves", "stays") and tick == opened[name] + 10:
                    company[name] = stage.summon("villager", 8.5, -40, z+.5, "NoAI:1b," + STRONG)
                elif name == "leaves" and tick == opened[name] + 30:
                    stage.setup(f"tp {company[name]} 30.5 -60 30.5")
                else:
                    continue
                done.append([name, tick])
        return {"lanes": lanes, "opened": opened, "happened": done, "paths": watch.paths, "events": watch.events}

    for n in range(2):
        context.case(f"all lanes trial {n}", trial)
