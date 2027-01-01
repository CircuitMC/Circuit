# SPDX-License-Identifier: AGPL-3.0-only
"""Compare lanes within a trial, then compare the same lane under different rules.
A flag surviving summon with no approach tests targeting. Reaching a closed door without
cracks points to a separate breaking rule. Cracks without destruction separate progress
from permission to remove the door. Check resets and drops after the first crack in
each interrupted lane. In the rule change trial the first visible crack starts a shared
40-tick delay. Attribute that interruption only to lanes already showing progress.
Seed 521, three trials for each difficulty on oak, copper, iron, reversed oak, oak with
the flag off, and oak placed during pursuit. Repeat Hard without griefing and twice
per interruption. Each lane holds one walker and one stationary villager.
"""
from probekit.corridor import STRONG, Watch, corridor, door
from probekit.scenes import Scene, entities, entity

LANES = ("oak", "copper", "iron", "west", "disabled", "pursuit")


def run(context):
    stage = Scene(context, "alice")
    server = context.server
    viewer = stage.players["alice"]
    stage.setup("gamemode spectator alice", "tp alice 8.5 -39 8.5", "time set midnight")

    def trial(mode, action):
        stage.setup("?kill @e[type=!player]", f"?difficulty {mode}")
        server.step(21)
        stage.setup("?kill @e[type=!player]")
        server.rules(mob_griefing=action != "off")
        subjects, plan = {}, {}
        for i, kind in enumerate(("zombie", "husk")):
            for j, lane in enumerate(LANES):
                # Shared stone walls keep every door close enough for the same listener.
                z = -3 + 2*(i*len(LANES) + j)
                corridor(server, z)
                stage.summon("villager", 14.5, -40, z+.5, "NoAI:1b," + STRONG)
                plan[z] = (kind, lane)
        server.step(3)
        viewer.rows()
        watch = Watch(context, viewer)
        for z, (kind, lane) in plan.items():
            if lane != "pursuit":
                door(server, z, lane if lane in ("copper", "iron") else "oak", west=lane == "west")
            data = STRONG + f",CanBreakDoors:{int(lane != 'disabled')}b,CanPickUpLoot:0b"
            subjects[str(z)] = stage.summon(kind, 2.5, -40, z+.5, data)
        before = {z: entity(server, who, "UUID CanBreakDoors") for z, who in subjects.items()}
        due, applied, placed = {}, [], {}
        for tick in range(1, 381):
            server.step()
            cracks = watch.sample(tick, subjects)
            for z, (_, lane) in plan.items():
                if lane == "pursuit" and z not in placed:
                    pos = watch.paths[str(z)][-1][1]
                    if pos and pos[0] >= 5.5:
                        door(server, z)
                        placed[z] = tick
            if action == "stop" and cracks:
                due.setdefault("griefing", tick+40)
            if action == "death":
                for crack in cracks:
                    z = str(crack.get("location", crack.get("position", {})).get("z"))
                    if z in subjects:
                        due.setdefault(z, tick+40)
            for key, at in due.items():
                if tick == at:
                    if key == "griefing":
                        server.rules(mob_griefing=False)
                    else:
                        stage.setup(f"kill {subjects[key]}")
                    applied.append([key, tick])
        return {"lanes": plan, "start": before, "pursuit": placed, "interruptions": applied,
                "paths": watch.paths, "events": watch.events, "drops": entities(server, "@e[type=item]", "Item Pos")}

    for mode, action in (("easy", "on"), ("normal", "on"), ("hard", "on"), ("hard", "off"),
                         ("hard", "death"), ("hard", "stop")):
        for i in range(2 if action in ("death", "stop") else 3):
            context.case(f"{mode} {action} trial {i}", lambda: trial(mode, action))
