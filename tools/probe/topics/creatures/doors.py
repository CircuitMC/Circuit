# SPDX-License-Identifier: AGPL-3.0-only
"""The doors corridor of behavior/navigation.txt, with its lower half at placing.TARGET.

Positions are after each tick, omitting repeats. The spectator's packets are in arrival order.
In the pursuit trials, put the door in the empty frame once the creature has walked three
blocks toward its target. Keep watching after passage to catch the closing of a door.
Interruptions follow the first breaking packet. If none arrives the case says so.
"""
from probekit import ProbeError, snbt
from probekit.clicking import told
from probekit.placing import changed_cells


def run(context):
    server = context.server
    states = context.reports.states()
    kinds, sounds = (context.reports.names(name) for name in ("entity_type", "sound_event"))
    server.setup("tick rate 1000")
    spectator = server.join("alice")
    server.setup("gamemode spectator alice", "tp alice 8.5 -39 11.5 180 15")
    server.step(3)

    def one(actor, material="oak", difficulty="hard", grief=True, breaker=True, west=False, pursuit=False, interrupt=None):
        server.setup("?kill @e[type=!player]")
        server.step(21)
        server.rules(mob_griefing=grief)
        server.setup("?kill @e[type=!player]", f"?difficulty {difficulty}", f"time set {13000 if actor == 'villager' else 18000}",
                     "?fill 1 -41 7 15 -38 9 stone", "fill 2 -40 8 14 -38 8 air", "setblock 8 -38 8 stone")
        if actor == "villager":
            server.setup("setblock 13 -40 8 red_bed[part=foot,facing=east]", "?setblock 14 -40 8 red_bed[part=head,facing=east]")
        server.step(3)
        server.setup("?kill @e[type=!player]")
        spectator.rows()
        events, positions = [], []

        def place(tick):
            side = "facing=west,hinge=right" if west else "facing=east,hinge=left"
            server.setup(*(f"?setblock 8 {y} 8 {material}_door[half={half},{side},open=false]"
                           for y, half in ((-40, "lower"), (-39, "upper"))))
            events.append([tick, "placed", material])

        def watch(tick):
            breaking = False
            for way, packet, params in spectator.rows():
                if way != "rx":
                    continue
                if packet in ("block_change", "multi_block_change"):
                    for offset, state in changed_cells([(way, packet, params)], states):
                        if offset in ((0, 0, 0), (0, 1, 0)):
                            events.append([tick, "block", offset[1], state])
                elif packet == "spawn_entity":
                    events.append([tick, packet, params["entityId"], kinds[params["type"]]])
                    if kinds[params["type"]] == "item":
                        item = snbt.answer(server.ask(f"data get entity {params['objectUUID']} Item"))
                        events.append([tick, "drop", params["entityId"], item])
                elif packet in ("sound_effect", "entity_sound_effect"):
                    events.append([tick, packet, told(params, packet, sounds),
                                   {k: v for k, v in params.items() if k in ("x", "y", "z", "entityId", "pitch")}])
                elif packet in ("animation", "world_event", "entity_destroy") or "block" in packet:
                    events.append([tick, packet, params])
                    if packet in ("block_break_animation", "block_destruction"):
                        breaking = True
            return breaking

        if not pursuit:
            place(0)
            server.step(2)
            watch(0)
        health = 'attributes:[{id:"minecraft:max_health",base:1024}],Health:1024f'
        data = 'Tags:["walker"],PersistenceRequired:1b,' + health
        if actor == "villager":
            data += ',VillagerData:{profession:"minecraft:none",level:1,type:"minecraft:plains"}'
            data += ',Brain:{memories:{"minecraft:home":{value:{pos:[I;14,-40,8],dimension:"minecraft:overworld"}}}}'
        else:
            target = "wither_skeleton" if actor.startswith("piglin") else "villager"
            server.setup(f"summon {target} 14.5 -40 8.5 {{NoAI:1b,PersistenceRequired:1b,{health}}}")
            if actor.startswith("piglin"):
                data += ",IsImmuneToZombification:1b"
            if actor in ("zombie", "husk"):
                data += f",CanPickUpLoot:0b,CanBreakDoors:{int(breaker)}b"
        server.setup(f"summon {actor} 2.5 -40 8.5 {{{data}}}")
        if actor in ("zombie", "husk"):
            events.append([0, "CanBreakDoors", snbt.answer(server.ask("data get entity @e[tag=walker,limit=1] CanBreakDoors"))])
        for tick in range(1, context.data["defaults"]["ticks"] + 1):
            server.step()
            breaking = watch(tick)
            pos = snbt.answer(server.ask("data get entity @e[tag=walker,limit=1] Pos"))
            if not positions or pos != positions[-1][1]:
                positions.append([tick, pos])
            if pursuit and pos and pos[0] >= 5.5:
                place(tick)
                pursuit = False
            if interrupt and breaking:
                events.append([tick, "interrupt", interrupt])
                if interrupt == "kill":
                    server.setup("kill @e[tag=walker]")
                else:
                    server.rules(mob_griefing=False)
                watch(tick)
                interrupt = None
        if interrupt:
            events.append([tick, "no breaking packet before timeout", interrupt])
        if pursuit:
            raise ProbeError("the creature never reached the mark for placing the door")
        if not positions[0][1] or not any(row[1] == "spawn_entity" and row[3] == actor for row in events):
            raise ProbeError("missing walker")
        for dy, half in enumerate(("lower", "upper")):
            if not any(row[1:3] == ["block", dy] and row[3].startswith(material + "_door[") and
                       f"half={half}" in row[3] and "open=false" in row[3] for row in events):
                raise ProbeError(f"no closed {half} half seen")
        return {"positions": positions, "events": events}

    for kind in ("zombie", "husk"):
        for level in ("easy", "normal", "hard"):
            context.case(f"{kind} oak {level}", lambda: one(kind, difficulty=level))
        context.case(f"{kind} oak hard west", lambda: one(kind, west=True))
        context.case(f"{kind} oak hard without griefing", lambda: one(kind, grief=False))
        context.case(f"{kind} oak hard without CanBreakDoors", lambda: one(kind, breaker=False))
        context.case(f"{kind} oak hard during pursuit", lambda: one(kind, pursuit=True))
        context.case(f"{kind} oak hard during pursuit without griefing", lambda: one(kind, pursuit=True, grief=False))
        for action in ("kill", "disable griefing"):
            context.case(f"{kind} oak hard then {action}", lambda: one(kind, interrupt=action))
        for door in ("copper", "iron"):
            context.case(f"{kind} {door} hard", lambda: one(kind, door))
    context.case("vindicator oak hard outside a raid", lambda: one("vindicator"))
    for kind in ("villager", "piglin", "piglin_brute"):
        for door in ("oak", "copper"):
            context.case(f"{kind} {door} normal", lambda: one(kind, door, "normal", grief=False))
