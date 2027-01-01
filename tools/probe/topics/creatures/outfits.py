# SPDX-License-Identifier: AGPL-3.0-only
"""A consumed stack alone does not show equipment. Check the ejected item, remaining
stack, target gear and observer together. A restricted item that works only for its named
wearer tests allowed_entities, a removed component tests fallback to item kind. The player
stands or crouches with the outlet at head height. On mounts compare cargo capacity and
body drop chances after removal and a confirmed reload. Seed 467, one per fixed layout.
"""
from probekit.scenes import BODY, MENU, Scene, entities, entity, player_slots, unload, value

GEAR = ("equipment ArmorItems HandItems ArmorDropChances HandDropChances drop_chances body_armor_item "
        "body_armor_drop_chance Items ChestedHorse Strength")


def run(context):
    server = context.server
    stage = Scene(context, "alice", "bob", packets=BODY + MENU)
    stage.setup("time set midnight")

    def dispense(kind, item, occupied, crouch=False, raised=False):
        stage.clear((5.5, .5), (3.5, .5))
        y = -59 if raised else -60
        stage.setup(f"setblock 0 {y} 3 dispenser[facing=north]", f"item replace block 0 {y} 3 container.0 with {item}")
        if kind == "player":
            who = "alice"
            stage.setup("tp alice 0.5 -60 2.5 0 0")
            stage.players["alice"].sneak(crouch)
        else:
            who = stage.summon(kind, .5, -60, 2.5, "NoAI:1b" if kind != "armor_stand" else "")
        if occupied:
            stage.setup(f"item replace entity {who} armor.head with golden_helmet")
        server.step(4)
        stage.take()
        try:
            stage.setup(f"setblock 1 {y} 3 redstone_block")
            log = []
            for _ in range(7):
                server.step()
                log.append({"target": player_slots(server) if who == "alice" else entity(server, who, GEAR),
                            "inside": value(server.ask(f"data get block 0 {y} 3 Items")),
                            "drops": entities(server, "@e[type=item]", "Item Pos"), "view": stage.take()})
            return log
        finally:
            stage.players["alice"].sneak(False)

    for kind in ("zombie", "husk", "zombie_villager", "wither_skeleton", "armor_stand", "player"):
        items = ("iron_helmet", "iron_helmet[!minecraft:equippable]",
                 'paper[equippable={slot:head,allowed_entities:"minecraft:zombie"}]',
                 f'paper[equippable={{slot:head,allowed_entities:"minecraft:{kind}"}}]')
        for item in dict.fromkeys(items):
            for occupied in (False, True):
                context.case(f"{kind} {item} occupied {occupied}", lambda: dispense(kind, item, occupied))
    for crouch in (True, False):
        for y in (False, True):
            context.case(f"player crouch {crouch} raised {y}", lambda: dispense("player", "iron_helmet", False, crouch, y))

    def mount(kind):
        stage.clear((.5, .5), (3.5, .5))
        who = stage.summon(kind, .5, -60, 2.5, "NoAI:1b,Tame:1b" + (",Strength:2" if kind == "llama" else ""))
        server.step(2)
        result = {"before": entity(server, who, GEAR)}
        if kind != "horse":
            stage.setup(f"item replace entity {who} horse.chest with chest")
            result["slots"] = [server.ask(f"item replace entity {who} horse.{i} with stick {i+1}") for i in ((0, 5, 6) if kind == "llama" else (0, 14))]
        if kind in ("horse", "llama"):
            item = "red_carpet" if kind == "llama" else "iron_horse_armor"
            stage.setup(f"item replace entity {who} armor.body with {item}")
            result["worn"] = entity(server, who, GEAR)
            stage.setup(f"item replace entity {who} armor.body with air")
        result["changed"] = entity(server, who, GEAR)
        result["away"] = unload(stage, 0, 0, [who], lambda: server.step(40))
        result["back"] = entity(server, who, GEAR)
        return result

    for kind in ("donkey", "mule", "llama", "horse"):
        context.case(f"reload {kind}", lambda: mount(kind))
