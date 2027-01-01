# SPDX-License-Identifier: AGPL-3.0-only
"""Which tags of a summoned entity are kept: every type with the common tags at once, and one
type of each kind with each tag read back.

The world is frozen, so nothing that counts, falls or dies changes between the summon and the reading.
"""
from probekit.talk import converse
from probekit.talk import packs as prepare   # noqa: F401

# Of every entity, of living ones, of those with a mind, and of those that grow up. The last ones exist nowhere.
EVERY = {"CustomName": None, "CustomNameVisible": "1b", "Silent": "1b", "NoGravity": "1b", "Glowing": "1b", "Invulnerable": "1b", "Fire": "77s",
         "Air": "123s", "TicksFrozen": "5", "HasVisualFire": "1b", "PortalCooldown": "9", "Rotation": "[90f,10f]", "Motion": "[0.25d,0d,-0.25d]",
         "FallDistance": "2.5f", "fall_distance": "2.5d", "data": "{a:1}"}
LIVING = {"Health": "3f", "AbsorptionAmount": "0f", "HurtTime": "4s", "attributes": '[{id:"minecraft:max_health",base:12d},{id:"minecraft:movement_speed",base:0d}]',
          "active_effects": '[{id:"minecraft:resistance",duration:900,amplifier:1b}]', "Team": '"red"', "FallFlying": "1b"}
MIND = {"NoAI": "1b", "PersistenceRequired": "1b", "CanPickUpLoot": "1b", "LeftHanded": "1b", "DeathLootTable": '"minecraft:entities/bat"',
        "DeathLootTableSeed": "7L", "HandItems": '[{id:"minecraft:stick",count:1},{}]', "ArmorItems": '[{},{},{},{id:"minecraft:carved_pumpkin",count:1}]',
        "HandDropChances": "[0.5f,0f]", "equipment": '{mainhand:{id:"minecraft:stick",count:1}}', "drop_chances": "{mainhand:0.5f}"}
YOUNG = {"Age": "-500", "ForcedAge": "3", "InLove": "40", "IsBaby": "1b"}
NOWHERE = {"Nonsense": "5", "Deep": "{a:[1,2]}"}
TAGS = {**EVERY, **LIVING, **MIND, **YOUNG, **NOWHERE}
# One type of each kind for the slower questions: one tag alone, a later merge, and values of a wrong kind.
KINDS = ("cow", "sheep", "villager", "zombie", "horse", "wolf", "slime", "iron_golem", "cod", "armor_stand", "arrow", "snowball", "minecart",
         "chest_minecart", "item", "tnt", "falling_block", "item_frame", "text_display", "interaction", "experience_orb", "area_effect_cloud")
WRONG = {"NoGravity": '"x"', "Health": '"x"', "attributes": "5", "Tags": "5", "CustomName": "5", "Motion": "[1d]", "Rotation": '"x"', "Silent": "300",
         "active_effects": '[{id:"minecraft:nope",duration:5}]', "HandItems": '[{id:"minecraft:nope",count:1}]', "Team": '"nope"', "UUID": "[I;1]",
         "Passengers": "[{}]", "PersistenceRequired": "2.7d"}
UNKNOWN = '[{id:"minecraft:nope",base:1d},{id:"minecraft:max_health",base:12d}]'
ALONE = ("NoGravity", "PersistenceRequired", "attributes", "Nonsense", "Invulnerable", "Silent", "Health", "data")


def run(context):
    types = sorted(name.removeprefix("minecraft:") for name in context.reports.names("entity_type").values())
    tags = {**TAGS, "CustomName": '"Bob"' if context.version.form("text_component") == "snbt" else "'\"Bob\"'"}
    def body(name, values):
        return "{" + ",".join([f'Tags:["{name}"]', *(f"{key}:{value}" for key, value in values.items())]) + "}"

    def read(name, keys):
        return [f"> data get entity @e[tag={name},limit=1] {key}" for key in keys]

    cases = [{"name": "start", "lines": ["~ gamerule sendCommandFeedback true", "~ difficulty normal", "~ team add red", "~ tp @s 0.5 -60 0.5", "~ gamemode creative",
                                         "> tick freeze"]}]
    # Every type: is it summoned at all, and does it keep what every entity has and what every creature has?
    for kind in types:
        if kind not in ("player", "fishing_bobber"):
            one = f"@e[tag=a_{kind},limit=1]"
            cases.append({"name": f"every type: {kind}", "lines": [
                f"> summon {kind} 8 -60 8 {body('a_' + kind, tags)}",
                f"> execute if data entity {one} {{CustomNameVisible:1b,Silent:1b,NoGravity:1b,Glowing:1b,Invulnerable:1b,Fire:77s}}",
                f"> execute if data entity {one} {{NoAI:1b,PersistenceRequired:1b,Health:3f}}", *read("a_" + kind, ["attributes", "Nonsense"])]})
    for kind in KINDS:
        cases.append({"name": f"all tags: {kind}", "lines": read("a_" + kind, tags)})
        lines = []
        for key in ALONE:
            lines += [f"> summon {kind} 8 -60 8 {body(f'o_{kind}_{key}', {key: tags[key]})}", *read(f"o_{kind}_{key}", [key])]
        lines += [f"> summon {kind} 8 -60 8 {{Tags:[\"m_{kind}\"]}}", f"> data merge entity @e[tag=m_{kind},limit=1] {body('m_' + kind, tags)}", *read("m_" + kind, tags)]
        cases.append({"name": f"one tag and a merge: {kind}", "lines": lines})
    for kind in ("cow", "zombie", "arrow", "minecart"):
        lines = []
        for at, (key, value) in enumerate([*WRONG.items(), ("attributes", UNKNOWN)]):
            name = f"w_{kind}_{at}"
            lines += [f"> summon {kind} 8 -60 8 " + ("{Tags:5}" if key == "Tags" else body(name, {key: value}))]
            lines += read(name, [] if key in ("Tags", "UUID") else [key])
        cases.append({"name": f"wrong values: {kind}", "lines": lines})
    converse(context, cases)
