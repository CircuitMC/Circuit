# SPDX-License-Identifier: AGPL-3.0-only
"""One right click with two leads in the hand, then another one. `tied`: whether the body names a holder afterwards;
`held`: what is left in the hand; `lying`: the items on the ground."""
from probekit.stage import FLOOR, Stage

# What is no body that a hand can reach, or ends the scene by itself.
SKIP = {"player", "marker", "lightning_bolt", "fishing_bobber", "ender_dragon", "wither", "item", "experience_orb", "tnt", "falling_block", "evoker_fangs",
        "area_effect_cloud", "block_display", "item_display", "text_display", "eye_of_ender", "firework_rocket", "ominous_item_spawner", "arrow",
        "spectral_arrow", "trident", "fireball", "small_fireball", "dragon_fireball", "wither_skull", "wind_charge", "breeze_wind_charge", "shulker_bullet",
        "llama_spit", "snowball", "egg", "ender_pearl", "experience_bottle", "potion", "splash_potion", "lingering_potion", "painting"}
YOUNG = ("cow", "wolf", "cat", "frog", "fox", "goat", "bee", "horse", "hoglin", "dolphin", "squid", "sniffer", "villager")


def run(context):
    server = context.server
    stage = Stage(context, "alice")
    server.setup("time set midnight", "tick rate 100")
    owner = "Owner:[I;1,2,3,4],Tame:1b"

    def click(kind, data="", mode="survival", sneak=False):
        stage.clear((0, 0), height=9)
        server.setup(f"gamemode {mode} alice")
        other = stage.summon(kind, 0.5, FLOOR, 2.2, "NoAI:1b,NoGravity:1b,Silent:1b" + ("," + data if data else ""))
        stage.hold("alice", "lead 2")
        server.step(2)
        stage.id(other)
        result = []
        if sneak:
            stage.players["alice"].sneak(True)
        for _ in range(2):
            stage.interact("alice", other)
            server.step(1)
            answer = " ".join(server.ask(f"execute if data entity {other} leash"))
            result.append({"tied": "passed" in answer, "held": stage.held("alice"), "lying": [f"{one['count']} {one['id']}" for one in stage.drops()]})
        if sneak:
            stage.players["alice"].sneak(False)
        return result

    kinds = sorted(set(stage.kinds.values()) - SKIP)
    for kind in kinds:
        context.case(kind, lambda: click(kind))
    for kind in YOUNG:
        context.case(f"young {kind}", lambda: click(kind, "Age:-24000"))
    for kind in ("wolf", "cat", "parrot", "horse", "llama"):
        context.case(f"{kind} of somebody else", lambda: click(kind, owner))
    context.case("angry wolf", lambda: click("wolf", "AngerTime:400,AngryAt:[I;1,2,3,4]"))
    context.case("wolf in creative mode", lambda: click("wolf", mode="creative"))
    context.case("wolf, sneaking", lambda: click("wolf", sneak=True))
