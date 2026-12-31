# SPDX-License-Identifier: AGPL-3.0-only
"""Before each death the random sequence of the creature's loot table is reset, without the world's seed and the name.
The number drawn from the sequence afterwards shows how far the death has moved it."""
import re

from probekit.stage import FLOOR, Stage

SALTS = range(8)
PLAIN = ("allay", "armadillo", "axolotl", "bat", "bee", "blaze", "bogged", "breeze", "camel", "cat", "cave_spider", "chicken", "cod", "cow", "creeper",
         "dolphin", "donkey", "drowned", "elder_guardian", "enderman", "evoker", "fox", "frog", "ghast", "glow_squid", "goat", "guardian", "hoglin",
         "horse", "husk", "iron_golem", "llama", "magma_cube", "mooshroom", "mule", "ocelot", "panda", "parrot", "phantom", "pig", "piglin",
         "piglin_brute", "pillager", "polar_bear", "pufferfish", "rabbit", "ravager", "salmon", "sheep", "shulker", "silverfish", "skeleton",
         "skeleton_horse", "slime", "sniffer", "snow_golem", "spider", "squid", "stray", "strider", "tadpole", "tropical_fish", "turtle", "vex",
         "villager", "vindicator", "wandering_trader", "warden", "witch", "wither_skeleton", "wolf", "zoglin", "zombie", "zombie_horse",
         "zombie_villager", "zombified_piglin")
FORMS = {"magma_cube": "Size:0", "slime": "Size:0", "sheep": "Color:14b"}
MORE = (("slime", "Size:1"), ("magma_cube", "Size:1"), ("sheep", "Color:3b,Sheared:1b"), ("mooshroom", 'Type:"brown"'), ("cow", "Age:-24000"),
        ("chicken", "Age:-24000"), ("zombie", "IsBaby:1b"))


def run(context):
    server = context.server
    stage = Stage(context, "alice")
    server.setup("time set midnight", "tick rate 100")
    kinds = set(stage.kinds.values())
    stage.clear((0, -6))

    def deaths(kind, form, how):
        sequence = f"minecraft:entities/{kind}"
        weapon = {"by hand": "air", "with looting": "iron_sword[enchantments=" + (
            "{looting:3}" if context.version.form("text_component") == "snbt" else '{levels:{"minecraft:looting":3}}') + "]"}.get(how, "air")
        stage.hold("alice", weapon)
        result = []
        for salt in SALTS:
            still = "NoAI:1b,NoGravity:1b,Silent:1b" + ("," + form if form else "") + (",Fire:200s" if how == "burning" else "")
            victim = stage.summon(kind, 0.5, FLOOR, 2.5, still)
            stage.setup(f"random reset {sequence} {salt} false false")
            cause = "generic_kill" if how == "without a player" else "player_attack by alice"
            stage.setup(f"damage {victim} 10000 {cause}")
            stacks = stage.drops()
            after = re.search(r"\d+", server.ask(f"random value 1..1000000000 {sequence}")[0]).group(0)
            result.append({"stacks": stacks, "next": int(after)})
            stage.setup("?kill @e[type=!player]")
            server.step(1)
        return result

    for kind in PLAIN:
        if kind in kinds:
            for how in ("by hand", "with looting", "without a player"):
                context.case(f"{kind} {how}", lambda: deaths(kind, FORMS.get(kind, ""), how))
    for kind in ("cow", "chicken", "pig", "sheep", "rabbit", "cod", "salmon", "hoglin", "zombie"):
        context.case(f"{kind} burning", lambda: deaths(kind, FORMS.get(kind, ""), "burning"))
    for kind, form in MORE:
        context.case(f"{kind} {{{form}}} with looting", lambda: deaths(kind, form, "with looting"))
