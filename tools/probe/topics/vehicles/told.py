# SPDX-License-Identifier: AGPL-3.0-only
"""A player sits on a body of every kind, born facing 30 20, and a command moves the body: once without angles, once
with 90 10; then `rotate` turns it to 0 30. Kept are the moves the rider is told of, and where the body says that it
faces. Then the same for towers of bodies without a player, which are filmed.
Seed 1729, one body per kind.
"""
from probekit import ProbeError
from probekit.film import Film

KINDS = """item_display block_display text_display interaction armor_stand item experience_orb end_crystal tnt falling_block
arrow spectral_arrow trident snowball egg ender_pearl eye_of_ender experience_bottle {potion} firework_rocket fireball small_fireball
dragon_fireball wither_skull wind_charge breeze_wind_charge shulker_bullet llama_spit evoker_fangs area_effect_cloud
oak_boat bamboo_chest_raft minecart hopper_minecart
zombie skeleton creeper cow cod endermite silverfish slime ghast phantom shulker bat bee squid vex allay villager iron_golem snow_golem
warden breeze creaking dolphin guardian blaze horse pig camel strider happy_ghast""".split()
TOLD = ("position", "entity_teleport", "sync_entity_position", "vehicle_move", "entity_move_look", "rel_entity_move", "entity_look",
        "entity_head_rotation")
STILL = {"item": 'Item:{id:"minecraft:stone",count:1},PickupDelay:32767', "falling_block": 'BlockState:{Name:"minecraft:stone"},Time:1',
         "tnt": "fuse:400", "area_effect_cloud": "Duration:400,Radius:1f", "interaction": "width:1f,height:1f"}


TOWERS = {
    "on a display": 'summon item_display 8.5 -60 8.5 {Tags:[low],Rotation:[30f,20f],Passengers:[{id:"minecraft:cow",NoAI:1b,Tags:[mid],'
                    'Rotation:[50f,5f],Passengers:[{id:"minecraft:pig",NoAI:1b,Tags:[top],Rotation:[-20f,0f]}]}]}',
    "on a zombie": 'summon zombie 8.5 -60 8.5 {NoAI:1b,Tags:[low],Rotation:[30f,20f],Passengers:[{id:"minecraft:armor_stand",'
                   'Tags:[mid],Rotation:[50f,5f],Passengers:[{id:"minecraft:item_display",Tags:[top],Rotation:[-20f,0f]}]}]}',
    "in a cart": 'summon minecart 8.5 -60 8.5 {Tags:[low],Rotation:[30f,0f],Passengers:[{id:"minecraft:cow",NoAI:1b,Tags:[mid],'
                 'Rotation:[50f,5f],Passengers:[{id:"minecraft:pig",NoAI:1b,Tags:[top],Rotation:[-20f,0f]}]}]}',
    "in a boat": 'summon oak_boat 8.5 -60 8.5 {Tags:[low],Rotation:[30f,0f],Passengers:[{id:"minecraft:cow",NoAI:1b,Tags:[mid],'
                 'Rotation:[50f,5f]},{id:"minecraft:pig",NoAI:1b,Tags:[top],Rotation:[-20f,0f]}]}',
}
ORDERS = ("tp @e[tag=low] 5.5 -60 5.5 90 10", "tp @e[tag=low] 6.5 -60 5.5", "rotate @e[tag=low,limit=1] 0 30", "tp @e[tag=low] ~ ~ ~ ~20 ~-40",
          "tp @e[tag=mid] 7.5 -60 5.5 45 15")


def prepare(context):
    context.film = Film(context.server)


def run(context):
    s = context.server
    s.setup("tick rate 100")
    alice = s.join("alice")
    s.setup("effect give alice resistance infinite 4 true", "effect give alice fire_resistance infinite 0 true")
    s.step(3)

    def told():
        found = []
        for kind, packet, params in alice.rows():
            if kind == "rx" and packet in TOLD:
                found.append([packet, {k: v for k, v in params.items() if k not in ("entityId", "teleportId")}])
        return found

    def led(kind):
        s.setup("?ride alice dismount", "tp alice 2.5 -60 2.5 0 0", "?kill @e[type=!player]")
        s.step(21)
        s.setup("?kill @e[type=!player]")
        s.step(21)
        s.setup(f"summon {kind} 8.5 -60 8.5 {{NoAI:1b,Rotation:[30f,20f],Tags:[mount]"
                f"{',' + STILL[kind] if kind in STILL else ''}}}")
        s.step(1)   # Circuit finds a body one tick after it was summoned
        s.setup("ride alice mount @e[tag=mount,limit=1]")
        s.step(2)
        alice.rows()
        result = {}
        for name, order in (("without angles", "tp {} 5.5 -60 5.5"), ("with angles", "tp {} 5.5 -60 5.5 90 10"), ("rotate", "rotate {} 0 30")):
            result[name] = context.film.follow(1, lambda t: {"told": told()},
                                               lambda rows: [row["Rotation"] for row in rows if "Tags" in row],
                                               [order.format("@e[tag=mount,limit=1]")])
        return result

    def lasting(kind):
        try:
            return led(kind)
        except ProbeError as error:
            if "No entity was found" not in str(error):
                raise
            return {"gone": True}   # what flies or falls has hit the floor by then

    for kind in KINDS:
        kind = kind.format(potion=s.version.name("entity", "thrown_splash_potion").removeprefix("minecraft:"))
        if kind == "happy_ghast" and not s.version.can("happy_ghast"):
            continue
        context.case(kind, lambda: lasting(kind))

    def tower(summon):
        s.setup("?ride alice dismount", "tp alice 2.5 -60 2.5 0 0", "?kill @e[type=!player]")
        s.step(21)
        s.setup("?kill @e[type=!player]")
        s.step(21)
        s.setup(summon)
        s.step(3)
        return {order: context.film.record(2, lambda rows: {row["Tags"][0]: row["Rotation"] for row in rows if row.get("Tags")}, [order])
                for order in ORDERS}

    for name, summon in TOWERS.items():
        context.case(name, lambda: tower(summon))
