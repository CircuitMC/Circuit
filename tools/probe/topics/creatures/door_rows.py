# SPDX-License-Identifier: AGPL-3.0-only
"""Parallel corridors with one villager each, on its way to a bed. A half names its z, its
height and its x. Two or three doors that open before the first one closes show whether a
villager keeps several in mind. In the other lanes something happens five ticks after the
door opened: compare with the plain lane, where the door closes about 23 ticks after it.
Closing without a villager near the door, or none at all, are the results to look for. A
lane whose door never opened says nothing. Seed 383, two trials of each
set of lanes, then two with an unload.
"""
from probekit.corridor import STRONG, Watch, corridor, door
from probekit.scenes import Scene, check, unload

# The doors of a lane by their x. The bed is at the east end unless it says so.
LANES = {"plain": (8,), "pair": (6, 8), "three": (6, 8, 10), "abutting": (7, 8), "double": (8,), "bed": (8,),
         "broken": (8,), "shut": (8,), "powered": (8,), "killed": (8,), "fright": (8,), "occupied": (8,)}


# A door that is open from the start, by hand or by power; two villagers one after the other,
# the first or the second of them with the nearer bed; and doors at growing distances from
# the bed, which a villager reaches before it would have closed them.
OTHERS = {"ajar": (8,), "lit": (8,), "near_first": (8,), "near_second": (8,), "abutting_bed": (7, 8),
          "bed_2": (8,), "bed_4": (8,), "bed_5": (8,), "pair_bed": (6, 8)}
BEDS = {"bed": 11, "near_first": 12, "abutting_bed": 11, "bed_2": 10, "bed_4": 12, "bed_5": 13, "pair_bed": 10}
# The bed of a second villager two blocks behind.
SECOND = {"near_first": 14, "near_second": 12}


def run(context):
    server = context.server
    stage = Scene(context, "alice")
    viewer = stage.players["alice"]
    stage.setup("gamemode spectator alice", "tp alice 8.5 -38 8.5 0 35", "time set 13000")

    def trial(names, away=False):
        stage.setup("?kill @e[type=!player]")
        server.step(21)
        stage.setup("?kill @e[type=!player]")
        lanes = {name: 3*i - 9 for i, name in enumerate(names)}
        subjects = {}
        for name, z in lanes.items():
            corridor(server, z)
            if name == "double":
                corridor(server, z+1)
                stage.setup(f"fill 2 -40 {z} 14 -38 {z+1} air", f"fill 8 -38 {z} 8 -38 {z+1} stone")
            for home in sorted({BEDS.get(name, 14), SECOND.get(name, BEDS.get(name, 14))}):
                stage.setup(f"?setblock {home-1} -40 {z} red_bed[part=foot,facing=east]",
                            f"?setblock {home} -40 {z} red_bed[part=head,facing=east]")
            for x in {**LANES, **OTHERS}[name]:
                door(server, z, x=x)
            if name == "double":
                for y, half in ((-40, "lower"), (-39, "upper")):
                    stage.setup(f"?setblock 8 {y} {z+1} oak_door[half={half},facing=east,hinge=right,open=false]")
            if name == "lit":
                stage.setup(f"setblock 8 -41 {z} redstone_block")
            elif name == "ajar":
                for y, half in ((-40, "lower"), (-39, "upper")):
                    stage.setup(f"?setblock 8 {y} {z} oak_door[half={half},facing=east,hinge=left,open=true]")
        server.step(3)
        viewer.rows()
        watch = Watch(context, viewer, every_x=True)
        for name, z in lanes.items():
            def walker(x, home):
                return stage.summon("villager", x, -40, z+.5, STRONG +
                    f',Brain:{{memories:{{"minecraft:home":{{value:{{pos:[I;{home},-40,{z}],dimension:"minecraft:overworld"}}}}}}}}')
            subjects[name] = walker(4.5 if name in SECOND else 3.5, BEDS.get(name, 14))
            if name in SECOND:
                subjects[name + " second"] = walker(2.5, SECOND[name])
        if "occupied" in lanes:
            subjects["occupant"] = stage.summon("villager", 8.5, -40, lanes["occupied"]+.5, "NoAI:1b," + STRONG)
        opened, done, absence = {}, [], None
        for tick in range(1, 161):
            server.step()
            watch.sample(tick, subjects)
            for name, z in lanes.items():
                if name not in opened and check(server, f"block 8 -40 {z} oak_door[open=true]"):
                    opened[name] = tick
            if away and len(opened) == len(lanes) and absence is None:
                absence = [tick, unload(stage, 8, 8, list(subjects.values()), lambda: server.step(30))]
                stage.setup("tp alice 8.5 -38 8.5 0 35")
            for name, z in lanes.items():
                if name in opened and tick == opened[name] + 5:
                    if name == "broken":
                        stage.setup(f"setblock 8 -40 {z} air")
                    elif name == "shut":
                        for y, half in ((-40, "lower"), (-39, "upper")):
                            stage.setup(f"?setblock 8 {y} {z} oak_door[half={half},facing=east,hinge=left,open=false]")
                    elif name == "powered":
                        stage.setup(f"setblock 8 -41 {z} redstone_block")
                    elif name == "killed":
                        stage.setup(f"kill {subjects[name]}")
                        subjects.pop(name)
                    elif name == "fright":
                        stage.summon("zombie", 13.5, -40, z+.5, "NoAI:1b," + STRONG)
                    else:
                        continue
                    done.append([name, tick])
            if "occupied" in opened and tick == opened["occupied"] + 60:
                stage.setup(f"kill {subjects.pop('occupant')}")
                done.append(["occupied", tick])
        return {"lanes": lanes, "opened": opened, "happened": done, "absence": absence,
                "paths": watch.paths, "events": watch.events}

    for n in range(2):
        context.case(f"all lanes trial {n}", lambda: trial(tuple(LANES)))
    for n in range(2):
        context.case(f"other lanes trial {n}", lambda: trial(tuple(OTHERS)))
    for n in range(2):
        context.case(f"an unload while the door is open trial {n}", lambda: trial(("plain", "pair"), away=True))
