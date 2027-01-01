# SPDX-License-Identifier: AGPL-3.0-only
"""A stack in the hand, dispenser or on the floor distinguishes failed use,
return and ejection. Check the mount too, including whether its passenger stayed.
Compare damage 237 with fresh shears and the altered component with plain gear
before tying eligibility to the item id. Seed 1729, one copy per fixed input.
"""
from probekit.scene import HEARD, RIDING, body, data, drops, packets
from probekit.stage import Stage

GEAR = "Pos equipment Saddle SaddleItem body_armor_item"
SEEN = HEARD + RIDING


def run(context):
    s = context.server
    s.setup("tick rate 100")
    stage = Stage(context, "alice", "bob")
    alice, bob = stage.players.values()

    def one(kind, gear, occupied, dispenser, mode):
        stage.clear((.5, -2.5), (3.5, -2.5))
        who = stage.summon(kind, .5, -60, .5, "NoAI:1b,NoGravity:1b,Tame:1b")
        s.step(2)
        target = stage.id(who)
        if occupied:
            s.setup(f"ride bob mount {who}")
        if mode in ("creative", "spectator"):
            s.setup(f"gamemode {mode} alice")
        if mode == "full":
            s.setup(*(f"item replace entity alice container.{i} with stone 64" for i in range(1, 36)))
        if dispenser:
            s.setup("setblock 0 -60 1 dispenser[facing=north]")
        s.step()
        result = {"before": body(s, who, GEAR)}
        for action, stack in (("equip", gear), ("shear", "shears[damage=237]" if mode == "last" else "shears")):
            if dispenser:
                s.setup(f"item replace block 0 -60 1 container.0 with {stack}")
            else:
                stage.hold("alice", stack)
            alice.rows()
            bob.rows()
            if dispenser:
                s.setup("setblock 0 -60 2 redstone_block")
                s.step(6)
                s.setup("setblock 0 -60 2 air")
            else:
                alice.send("use_entity", target=target, mouse=0, hand=0, sneaking=False)
                alice.request(op="settle")
            s.step(2)
            result[action] = {"mount": body(s, who, GEAR), "players": body(s, "alice", "Inventory"),
                              "drops": drops(s), "seen": [packets(context, c.rows(), SEEN) for c in (alice, bob)]}
            if dispenser:
                result[action]["dispenser"] = data(s.ask("data get block 0 -60 1 Items"))
        return result

    for kind, gear in (("pig", "saddle"), ("horse", "saddle"), ("horse", "iron_horse_armor"), ("happy_ghast", "white_harness")):
        if kind == "happy_ghast" and not context.version.can("happy_ghast"):
            continue
        for occupied in (False, True):
            for dispenser in (False, True):
                modes = ("survival", "last") if dispenser else ("survival", "last", "creative", "spectator", "full")
                for mode in modes:
                    label = f"{kind} {gear}, {'occupied' if occupied else 'empty'}, {'dispenser' if dispenser else 'hand'}"
                    context.case(f"{label}, {mode}", lambda: one(kind, gear, occupied, dispenser, mode))
                if context.version.can("sheared_equipment_trigger"):
                    slot = "saddle" if gear == "saddle" else "body"
                    modified = f'{gear}[equippable={{slot:"{slot}",allowed_entities:"minecraft:{kind}",equip_on_interact:true,can_be_sheared:false}}]'
                    context.case(f"{label}, modified", lambda: one(kind, modified, occupied, dispenser, "survival"))
