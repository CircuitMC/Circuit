# SPDX-License-Identifier: AGPL-3.0-only
"""A first transfer soon after the listener appears supports a shared clock. A fresh wait
suggests both ages matter. Compare the first golem with three frightened and five calm
rested villagers. Use the survivor's movement and golem memory to separate the end of panic
from the timeout after a sighting. Follow both across the trip. A missing golem is a trial
outcome, not evidence of a cooldown. Seed 431, six trials per group and interruption.
"""
from probekit.merchants import resident
from probekit.scenes import Scene, entity, hall, history, journal


def prepare(context):
    journal(context, {"first": ("@e[tag=first,limit=1]", "Gossips Brain Pos"),
                      "late": ("@e[tag=late,limit=1]", "Gossips Brain"),
                      "zombie": ("@e[type=zombie,limit=1]", "UUID Health"),
                      "golem": ("@e[type=iron_golem,limit=1]", "UUID")})


def run(context):
    server = context.server
    stage = Scene(context, "alice")
    stage.setup("gamemode spectator alice", "tp alice 5.5 -60 4.5", "execute in the_nether run forceload add 0 0")
    server.step(10)
    stage.setup("execute in the_nether run fill 1 99 1 6 104 6 stone hollow")
    player = ",".join(map(str, stage.uuid("alice")))

    def reset(size):
        stage.setup("?kill @e[type=!player]", "time set 10000")
        server.step(21)
        hall(server, width=size, depth=size)
        stage.setup("?kill @e[type=!player]")

    def trip(who):
        stage.setup(f"execute as {who} in the_nether run tp @s 3.5 100 3.5")
        server.step(40)
        far = entity(server, who, "Pos Brain Gossips")
        stage.setup(f"execute in the_nether as {who} in overworld run tp @s 3.5 -60 3.5")
        return far

    def talk(travel):
        reset(4)
        gossip = ",".join(f'{{Type:"{kind}",Value:100,Target:[I;{player}]}}' for kind in
                          ("major_positive", "minor_positive", "major_negative", "minor_negative", "trading"))
        who = stage.summon("villager", 1.5, -60, 1.5, f'Tags:["first"],Gossips:[{gossip}],' + resident("nitwit"))
        server.step(1200)
        far = trip(who) if travel else None
        stage.summon("villager", 2.5, -60, 2.5, 'Tags:["late"],' + resident("nitwit"))
        return {"away": far, "changes": history(server, 3800)}

    def group(count, action):
        reset(16)
        stage.setup("fill 0 -57 0 15 -55 15 air", "fill 0 -54 0 15 -54 15 glass")
        slept = server.game_time() - 20
        for i in range(count):
            tag = "first" if not i else f"v{i}"
            who = stage.summon("villager", 3.5+i%3, -60, 3.5+i//3,
                               f'Tags:["{tag}"],Brain:{{memories:{{"minecraft:last_slept":{{value:{slept}L}}}}}},' + resident("nitwit"))
            if not i:
                first = who
        if count == 3:
            # A low fence keeps a visible zombie from making contact. A solid wall is the sight control.
            stage.setup("fill 0 -60 2 15 -60 2 oak_fence")
            if action == "wall":
                stage.setup("fill 0 -59 2 15 -57 2 stone")
            zombie = stage.summon("zombie", 4.5, -60, 1.5, 'NoAI:1b,PersistenceRequired:1b,active_effects:[{id:"minecraft:fire_resistance",duration:2000}]')
        result = {"before": history(server, 1000 if count == 3 else 2800)}
        if count == 3:
            stage.setup(f"?kill {zombie}")
        result["no threat"] = history(server, 120)
        stage.setup("?kill @e[type=iron_golem]")
        if action == "trip":
            result["away"] = trip(first)
        result["no golem"] = history(server, 800)
        return result

    server.step(40)
    for i in range(6):
        for travel in (False, True):
            context.case(f"late listener travel {travel} trial {i}", lambda: talk(travel))
        for count, treatments in ((3, ("visible", "wall", "trip")), (5, ("calm", "trip"))):
            for action in treatments:
                context.case(f"{count} {action} trial {i}", lambda: group(count, action))
