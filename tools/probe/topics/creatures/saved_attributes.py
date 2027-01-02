# SPDX-License-Identifier: AGPL-3.0-only
"""Creatures whose saved data lists attributes: what a client is told when they appear and when a command changes one,
and what the data holds afterwards. A row is [tick, packet, contents]. The numbers in the packets are those of the
release's registry, so the lists compare by name with the report.

"leader" keeps the whole attribute lists of the zombies that were born with a bonus to their greatest health, with
their operations, and follows one of them for 200 turns. "birth of a spider" does the same for its effect.
"""
from probekit import field
from probekit.client import simple
from probekit.stage import FLOOR, Stage

WHOLE = ('{id:"minecraft:max_health",base:40.0d,modifiers:[{id:"ev:m",amount:4.0d,operation:"add_value"}]},'
         '{id:"minecraft:scale",base:1.5d},{id:"minecraft:follow_range",base:20.0d},'
         '{id:"minecraft:movement_speed",base:0.3d,modifiers:[{id:"ev:fast",amount:0.5d,operation:"add_multiplied_total"}]},'
         '{id:"minecraft:armor",base:5.0d},{id:"minecraft:attack_damage",base:9.0d},'
         '{id:"minecraft:knockback_resistance",base:0.5d},{id:"minecraft:gravity",base:0.04d},'
         '{id:"minecraft:step_height",base:1.0d},{id:"minecraft:jump_strength",base:0.5d},'
         '{id:"minecraft:safe_fall_distance",base:6.0d},{id:"minecraft:burning_time",base:0.5d},'
         '{id:"minecraft:max_absorption",base:4.0d},{id:"minecraft:tempt_range",base:12.0d},'
         '{id:"minecraft:spawn_reinforcements",base:0.25d},{id:"minecraft:attack_knockback",base:1.0d},'
         '{id:"minecraft:flying_speed",base:0.5d}')
REST = ("armor_toughness", "explosion_knockback_resistance", "fall_damage_multiplier", "movement_efficiency", "oxygen_bonus",
        "water_movement_efficiency", "luck", "attack_speed", "camera_distance", "waypoint_transmit_range", "waypoint_receive_range")
KINDS = ("zombie", "husk", "zombified_piglin", "skeleton", "spider", "creeper", "enderman", "slime", "iron_golem",
         "cow", "pig", "sheep", "chicken", "villager", "wolf", "horse", "bee", "cod", "endermite", "armor_stand")


def prepare(context):
    gather = ["data modify storage field:tmp r set value {}",
              "data modify storage field:tmp r.attributes set from entity @s attributes",
              "data modify storage field:tmp r.effects set from entity @s active_effects",
              "data modify storage field:tmp r.health set from entity @s Health",
              "data modify storage field:log rows append from storage field:tmp r"]
    spots = [f"{x}.5 -60 {z}.5" for x in range(-8, 12) for z in range(-8, 12)]
    context.server.pack("field", {
        "function:field/gather.mcfunction": "\n".join(gather) + "\n",
        **{f"function:field/{kind}.mcfunction": "\n".join(f"summon {kind} {at}" for at in spots) + "\n" for kind in ("zombie", "spider")}})


def run(context):
    server = context.server
    stage = Stage(context, "alice")
    alice = stage.players["alice"]
    server.setup("gamemode creative alice", "data modify storage field:log rows set value []")

    def watch(ticks, start=0):
        rows = []
        for tick in range(start, start + ticks):
            server.step(1)
            for way, packet, params in alice.rows():
                if way != "rx":
                    continue
                if packet == "entity_update_attributes":
                    rows.append([tick, "attributes", simple(params["properties"])])
                elif packet == "entity_metadata":
                    rows.append([tick, "settings", {str(one["key"]): simple(one.get("value")) for one in params["metadata"]}])
                elif packet in ("spawn_entity", "entity_effect", "damage_event", "hurt_animation", "entity_status"):
                    rows.append([tick, packet])
        return rows

    def one(kind, listed, health, commands=()):
        stage.clear((0, 0), radius=12)
        server.setup("gamemode creative alice")
        server.step(2)
        alice.rows()
        server.setup(f'summon {kind} 5.5 {FLOOR} 5.5 {{NoAI:1b,Tags:["subject"],attributes:[{listed}]{health}}}')
        rows = watch(6)
        for i, command in enumerate(commands):
            server.setup("?" + command)
            rows += watch(3, 6 + 3 * i)
        answers = [server.ask(f"data get entity @e[tag=subject,limit=1] {path}") for path in ("attributes", "Health")]
        return {"seen": rows, "data": answers}

    changes = ("attribute @e[tag=subject,limit=1] minecraft:max_health base set 30",
               "attribute @e[tag=subject,limit=1] minecraft:max_health modifier add ev:n 10 add_value",
               "attribute @e[tag=subject,limit=1] minecraft:max_health modifier remove ev:m",
               "attribute @e[tag=subject,limit=1] minecraft:max_health base set 6",
               "attribute @e[tag=subject,limit=1] minecraft:armor base set 7",
               "attribute @e[tag=subject,limit=1] minecraft:movement_speed modifier add ev:slow -0.25 add_multiplied_base",
               "attribute @e[tag=subject,limit=1] minecraft:luck base set 1",
               "effect give @e[tag=subject] speed 10 1", "effect give @e[tag=subject] strength 10 1",
               "damage @e[tag=subject,limit=1] 3", "effect clear @e[tag=subject]")
    for kind in KINDS:
        context.case(f"{kind} plain", lambda: one(kind, "", ""))
        context.case(f"{kind} listed", lambda: one(kind, WHOLE, ",Health:44.0f", changes))
    context.case("zombie wounded", lambda: one("zombie", WHOLE, ",Health:33.0f", ("damage @e[tag=subject,limit=1] 3",) * 2))
    rest = ",".join(f'{{id:"minecraft:{name}",base:0.5d}}' for name in REST
                    if context.version.can("waypoints") or not name.startswith(("camera", "waypoint")))
    for kind in ("zombie", "cow", "villager"):
        context.case(f"{kind} with the rest", lambda: one(kind, rest, ""))
    context.case("tame wolf", lambda: one("wolf", '{id:"minecraft:max_health",base:30.0d,modifiers:[{id:"ev:m",amount:4.0d,operation:"add_value"}]}',
                                          ",Owner:[I;1,2,3,4],Health:20.0f"))
    context.case("zombie too healthy", lambda: one("zombie", '{id:"minecraft:max_health",base:5.0d}', ",Health:20.0f"))

    def births(kind, condition, batches):
        stage.clear((0, 0), radius=12)
        server.setup("difficulty hard", f"time set {64 * 24000 + 18000}")
        for _ in range(batches):
            server.setup(f"function field:{kind}", f"?execute as @e[type={kind},{condition}] run function field:gather",
                         f"?tag @e[type={kind},{condition},limit=1] add kept", "?kill @e[type=!player,tag=!kept]")
            server.step(2)
        found = field.read_log(server, True).get("rows", [])
        server.setup("data modify storage field:log rows set value []")
        later = []
        for _ in range(4):
            later.append([server.ask(f"data get entity @e[tag=kept,limit=1] {path}") for path in ("Health", "attributes")])
            server.step(50)
        return {"found": found, "later": later}

    context.case("leader", lambda: births("zombie", 'nbt={attributes:[{id:"minecraft:max_health"}]}', 4))
    context.case("birth of a spider", lambda: births("spider", "nbt={active_effects:[{}]}", 2))
