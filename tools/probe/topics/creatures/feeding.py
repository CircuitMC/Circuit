# SPDX-License-Identifier: AGPL-3.0-only
"""Compare the hand, interaction credit and the animal separately. Consumption without InLove is
feeding or healing alone. Age and ForcedAge distinguish growth from ending a cooldown. The second
click tests refreshing love, toggling sit and matching dye. Compare failed and successful taming,
the bystander's metadata and the returning owner's view for changes that outlive the click.
For brown mooshrooms compare flower storage with the stew actually returned.
Seed 347, one per deterministic input and 32 fresh wild cats and wolves per taming food.
Reconnect for the first eight attempts per species, regardless of outcome, and for each dye.
"""
from probekit.scenes import BODY, MENU, Scene, entities, entity, full_inventory, owner, player_slots
from probekit.stage import trackers

STATE = "Age ForcedAge InLove LoveCause Health Tame Owner Sitting CollarColor variant Temper Type stew_effects"


def prepare(context):
    context.server.pack("stage", trackers(interact=("player_interacted_with_entity", {}), tame=("tame_animal", {})))


def run(context):
    server = context.server
    stage = Scene(context, "alice", "bob", packets=BODY + MENU)
    mine = owner(stage, "alice")
    players = {name: stage.uuid(name) for name in stage.players}
    stage.setup("time set noon")

    def feed(kind, food, data="", name="alice", mode="survival", hand=0, full=False, reconnect=False, clicks=2, flower=False):
        stage.clear((0.5, 0.5), (1.5, 0.5))
        stage.setup(f"gamemode {mode} {name}")
        if full:
            full_inventory(server, name)
        who = stage.summon(kind, 0.5, -60, 2.5, "NoAI:1b" + ("," + data if data else ""))
        if flower:
            stage.hold(name, "poppy")
            server.step(2)
            stage.interact(name, who)
            if full:
                stage.hold(name, "stone 64")
        count = 1 if food.endswith("_bucket") else 4
        stage.hold(name, f"{food} {count}", "weapon.offhand" if hand else "weapon.mainhand")
        server.step(2)
        stage.id(who)
        stage.events()
        stage.take()

        def seen():
            return {"animal": entity(server, who, STATE), "inventory": player_slots(server, name),
                    "drops": entities(server, "@e[type=item]", "Item"), "events": stage.events()["events"], "view": stage.take()}

        log = [seen()]
        for _ in range(clicks):
            stage.interact(name, who, hand)
            log.append(seen())
            server.step()
            log.append(seen())
        if reconnect:
            stage.players[name].quit()
            server.step(4)
            stage.players[name] = server.join(name, want=("advancements",))
            server.step(6)
            log.append(seen())
        return {"players": players, "observations": log}

    for kind, foods in {"chicken": ("wheat_seeds", "beetroot_seeds", "melon_seeds", "pumpkin_seeds", "torchflower_seeds", "pitcher_pod"),
                        "horse": ("carrot", "golden_carrot", "golden_apple"), "panda": ("bamboo",), "cow": ("wheat",)}.items():
        for food in foods:
            for age in (0, -24000, 6000):
                data = f"Age:{age}" + (",Tame:1b" if kind == "horse" else "")
                context.case(f"{kind} age {age} {food}", lambda: feed(kind, food, data))
    for kind, meat, tame in (("cat", "cod", "cod"), ("wolf", "beef", "bone")):
        for name in ("alice", "bob"):
            for posture, data in (("standing", mine), ("sitting", mine + ",Sitting:1b"), ("wild", "")):
                for health in (2, 40):
                    given = (data + "," if data else "") + f"Health:{health}f"
                    for food in ([meat, "cooked_beef"] if kind == "wolf" else [meat]):
                        context.case(f"{name} {food} {posture} {kind} health {health}", lambda: feed(kind, food, given, name))
            for color in ("red", "blue"):
                context.case(f"{name} {color} dye on sitting red {kind}",
                             lambda: feed(kind, color + "_dye", mine + ",Sitting:1b,CollarColor:14b", name, reconnect=True))
        for i in range(32):
            context.case(f"wild {kind} with {tame} try {i}", lambda: feed(kind, tame, clicks=1, reconnect=i < 8))
    for kind, food in (("cow", "bucket"), ("mooshroom", "bowl"), ("axolotl", "tropical_fish_bucket")):
        for hand in (0, 1):
            for mode in ("survival", "creative", "spectator"):
                for full in (False, True):
                    context.case(f"{kind} {food} hand {hand} {mode} full {full}",
                                 lambda: feed(kind, food, mode=mode, hand=hand, full=full, clicks=1))
                    if kind == "mooshroom":
                        context.case(f"brown after poppy hand {hand} {mode} full {full}",
                                     lambda: feed(kind, food, 'Type:"brown"', mode=mode, hand=hand, full=full, clicks=1, flower=True))
