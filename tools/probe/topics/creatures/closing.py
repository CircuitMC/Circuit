# SPDX-License-Identifier: AGPL-3.0-only
"""Each trial has four parallel corridors (z=2 alone, 6 following, 10 occupied, 14 powered).
For a follower, a later closing tied to its crossing implies shared passage. An occupied
threshold tests collision vs recognizing another walker. Closing against steady power would
override redstone. Compare both halves, the separate sounds and the path before deciding:
failure to approach or open says nothing about closing. Seed 353, four trials of each kind.
"""
from probekit.corridor import STRONG, Watch, corridor, door
from probekit.stage import Stage

LANES = (2, 6, 10, 14)


def run(context):
    server = context.server
    stage = Stage(context, "alice")
    viewer = stage.players["alice"]
    stage.setup("tick rate 1000", "gamemode spectator alice", "tp alice 8.5 -38 8.5 0 35", "time set 13000")

    def trial(kind, material):
        stage.setup("?kill @e[type=!player]")
        server.step(21)
        stage.setup("?kill @e[type=!player]")
        subjects = {}

        def walker(z, x, home, label):
            data = STRONG
            if kind == "villager":
                data += f',Brain:{{memories:{{"minecraft:home":{{value:{{pos:[I;{home},-40,{z}],dimension:"minecraft:overworld"}}}}}}}}'
            else:
                data += ",IsImmuneToZombification:1b"
            subjects[label] = stage.summon(kind, x, -40, z+.5, data)

        for z in LANES:
            corridor(server, z)
            if kind == "villager":
                for home in ((14, 12) if z == 6 else (14,)):
                    stage.setup(f"setblock {home-1} -40 {z} red_bed[part=foot,facing=east]",
                                f"?setblock {home} -40 {z} red_bed[part=head,facing=east]")
            else:
                stage.summon("wither_skeleton", 14.5, -40, z+.5, "NoAI:1b," + STRONG)
        server.step(3)
        viewer.rows()
        watch = Watch(context, viewer)
        for z in LANES:
            walker(z, 4.5, 14, str(z))
        # Give piglins sight of a target before putting the leaf in their way.
        for tick in range(-6, 0):
            server.step()
            watch.sample(tick, subjects)
        for z in LANES:
            door(server, z, material)
        server.step()
        watch.sample(0, subjects)
        walker(6, 2.5, 12, "following")
        subjects["occupant"] = stage.summon(kind, 8.5, -40, 10.5, "NoAI:1b," + STRONG)
        stage.setup("setblock 8 -41 14 redstone_block")
        for tick in range(1, 241):
            server.step()
            watch.sample(tick, subjects)
        return {"paths": watch.paths, "events": watch.events}

    for kind in ("villager", "piglin", "piglin_brute"):
        for material in ("oak", "copper"):
            for n in range(4):
                context.case(f"{kind} {material} trial {n}", lambda: trial(kind, material))
