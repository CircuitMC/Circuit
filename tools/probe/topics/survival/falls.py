# SPDX-License-Identifier: AGPL-3.0-only
"""Compare dirt, surviving wheat, drops and the next wheat draw, by height and griefing.
A mixture of dirt and intact crops at one height implies a chance. A creative-only or
mob-only difference separates the gates. Check the reported landings before counting.
World seed 173, sixteen independent landings per combination, wheat salts 0 through 15.
Only the named loot stream can be reset. A changed player position without input is
server transport. Velocity alone leaves the launch to the client. Compare both stances
and both strokes. A helmet can alter damage, wear or both without stopping the fall.
"""
from topics.survival.scene import Scene, changes, move, record_draw, sequence

MOTION = ("entity_velocity", "rel_entity_move", "entity_move_look", "sync_entity_position",
          "entity_teleport", "position", "entity_metadata", "update_health", "damage_event")


def run(context):
    s = Scene(context)
    s.server.rules(natural_regeneration=False)
    s.setup("tp bob 18.5 -58 12.5 135 15")
    s.step(4)

    def push(block, crouch):
        up = block == "slime_block"
        base = 13 if block == "stone" else 14
        s.clear(f"setblock {base} -60 8 sticky_piston[facing={'up' if up else 'east'}]",
                f"setblock {base if up else base + 1} {-59 if up else -60} 8 {block}")
        x, y = {"stone": (15.31, -60), "honey_block": (15.75, -59.0625), "slime_block": (14.5, -58)}[block]
        s.setup(f"tp alice {x} {y} 8.5")
        s.alice.rows()
        s.alice.sneak(crouch)
        move(s.alice, x, y, 8.5)
        s.step(2)
        s.flush()
        log = []
        try:
            for t in range(13):
                if t in (1, 7):
                    s.setup(f"setblock {base - 1} -60 8 {'redstone_block' if t == 1 else 'air'}")
                if t:
                    s.step()
                log.append([t, s.fields("entity alice", "Pos", "Motion", "OnGround"), s.watch(*MOTION)])
        finally:
            s.alice.sneak(False)
        return log

    for block in ("stone", "slime_block", "honey_block"):
        for crouch in (False, True):
            context.case(f"piston {block} crouch {crouch}", lambda: push(block, crouch))

    def spike(helmet):
        s.clear("effect give alice instant_health 1 9", "tp alice 8.5 -60 8.5", "setblock 8 -52 8 stone",
                "setblock 8 -53 8 pointed_dripstone[vertical_direction=down,thickness=tip]")
        if helmet:
            s.hold("iron_helmet", "armor.head")
        s.require("block 8 -53 8 pointed_dripstone")
        s.flush()
        log = []
        for tick in range(31):
            if tick == 1:
                s.setup("setblock 8 -52 8 air")
            if tick:
                s.step()
            changes(log, tick, [s.fields("entity alice", "Pos", "Health", "Inventory"),
                                s.check("block 8 -53 8 pointed_dripstone"), s.watch(*MOTION)])
        return {"fall": log, "items": s.items()}

    for helmet in (False, True):
        context.case(f"stalactite helmet {helmet}", lambda: spike(helmet))

    def land(actor, height, salt):
        s.clear("setblock 8 -61 8 farmland[moisture=7]", "setblock 8 -60 8 wheat[age=7]",
                "effect give alice instant_health 1 9")
        y = -60.0625
        if actor == "cow":
            target = "@e[tag=fall,limit=1]"
        else:
            target = "alice"
            s.setup(f"?gamemode {actor} alice", f"tp alice 8.5 {y + height} 8.5")
            s.alice.rows()
        s.require("block 8 -60 8 wheat[age=7]")
        s.setup(sequence("wheat", salt), record_draw("wheat"))
        untouched = s.data("storage lab:draw next")
        s.setup(sequence("wheat", salt))
        if actor == "cow":
            s.setup(f'summon cow 8.5 {y + height} 8.5 {{Silent:1b,Tags:["fall"]}}')
        course = []
        for tick in range(1, 15):
            if actor != "cow":
                dy = min(tick * .25, height)
                move(s.alice, 8.5, y + height - dy, 8.5, dy == height)
                s.alice.request(op="settle")
            s.step()
            state = s.fields(f"entity {target}", "Pos", "OnGround")
            course.append([state, s.blocks("8 -61 8 dirt", "8 -60 8 wheat[age=7]")])
            if state["OnGround"] and (actor == "cow" or dy == height):
                break
        s.setup(record_draw("wheat"))
        out = {"salt": salt, "course": course, "drops": s.items(), "picked up": s.data("entity alice Inventory"),
               "draws": [untouched, s.data("storage lab:draw next")]}
        if actor == "cow":
            s.setup("kill @e[tag=fall]")
            s.step(21)
        return out

    for grief in (True, False):
        s.server.rules(mob_griefing=grief)
        for actor in ("survival", "creative", "cow"):
            for height in (.5, 1, 2):
                context.case(f"{actor} falls {height} grief {grief}", lambda: [land(actor, height, i) for i in range(16)])
