# SPDX-License-Identifier: AGPL-3.0-only
"""One villager per corridor opens the door at x=8 and would close it 23 ticks later, about
2.3 blocks further on. Company either stands still from the tenth of these ticks or walks
behind it, and the walkers of the last lanes are faster. A closing at the usual tick means that the
company did not count or that the distance was still short enough; compare with "alone".
A lane whose door never opened says nothing. Seed 547, two trials of each set of lanes.
"""
from probekit.corridor import STRONG, Watch, corridor, door
from probekit.scenes import Scene, check

# Company that stands at an x with its feet at a height, and followers so many blocks behind.
STANDING = {"alone": None, "in": ("villager", 8.5), "before": ("villager", 7.5), "two_before": ("villager", 6.5),
            "behind": ("villager", 9.3), "cow": ("cow", 8.5), "zombie": ("zombie", 8.5), "stand": ("armor_stand", 8.5),
            "item": ("item", 8.5), "player": ("bob", 8.5)}
FOLLOWING = {"half": .5, "one": 1, "one_half": 1.5, "two_quarter": 2.25, "two_half": 2.5, "three": 3, "three_half": 3.5,
             "four": 4, "four_half": 4.5, "five": 5}
FAST = {"s52": .52, "s54": .54, "s56": .56, "s58": .58, "s60": .6, "s62": .62, "s64": .64, "s66": .66, "s70": .7,
        "shut": .5}


def run(context):
    server = context.server
    stage = Scene(context, "alice", "bob")
    viewer = stage.players["alice"]
    stage.setup("gamemode spectator alice", "tp alice 8.5 -38 8.5 0 35", "gamemode creative bob", "time set 13000")

    def trial(names):
        stage.setup("?kill @e[type=!player]", "tp bob 30.5 -60 30.5")
        server.step(21)
        stage.setup("?kill @e[type=!player]")
        lanes = {name: 3*i - 9 for i, name in enumerate(names)}
        subjects = {}
        for name, z in lanes.items():
            corridor(server, z)
            stage.setup(f"?fill -3 -41 {z-1} 1 -37 {z+1} stone", f"fill -2 -40 {z} 1 -38 {z} air",
                        f"?setblock 13 -40 {z} red_bed[part=foot,facing=east]", f"?setblock 14 -40 {z} red_bed[part=head,facing=east]")
            door(server, z)
        server.step(3)
        viewer.rows()
        watch = Watch(context, viewer, every_x=True)
        for name, z in lanes.items():
            speed = f',attributes:[{{id:"minecraft:movement_speed",base:{FAST[name]}d}}]' if name in FAST else ""
            body = f'PersistenceRequired:1b{speed}' if speed else STRONG
            home = f',Brain:{{memories:{{"minecraft:home":{{value:{{pos:[I;14,-40,{z}],dimension:"minecraft:overworld"}}}}}}}}'
            subjects[name] = stage.summon("villager", 4.5, -40, z+.5, body + home)
            if name in FOLLOWING:
                subjects[name + " second"] = stage.summon("villager", 4.5 - FOLLOWING[name], -40, z+.5, STRONG + home)
        opened, done = {}, []
        for tick in range(1, 101):
            server.step()
            watch.sample(tick, subjects)
            for name, z in lanes.items():
                if name not in opened and check(server, f"block 8 -40 {z} oak_door[open=true]"):
                    opened[name] = tick
                    if name == "shut":
                        for y, half in ((-40, "lower"), (-39, "upper")):
                            stage.setup(f"?setblock 8 {y} {z} oak_door[half={half},facing=east,hinge=left,open=false]")
                        done.append([name, tick])
                if name in opened and tick == opened[name] + 10 and STANDING.get(name):
                    kind, x = STANDING[name]
                    if kind == "bob":
                        stage.setup(f"tp bob {x} -40 {z}.5")
                    elif kind == "item":
                        stage.summon(kind, x, -40, z+.5, 'PickupDelay:32767s,Item:{id:"minecraft:stone",count:1}')
                    else:
                        stage.summon(kind, x, -40, z+.5, "NoGravity:1b" if kind == "armor_stand" else "NoAI:1b," + STRONG)
                    done.append([name, tick])
        return {"lanes": lanes, "opened": opened, "happened": done, "paths": watch.paths, "events": watch.events}

    for n in range(2):
        for title, names in (("standing", STANDING), ("following", FOLLOWING), ("fast", FAST)):
            context.case(f"{title} trial {n}", lambda: trial(tuple(names)))
