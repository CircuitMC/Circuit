# SPDX-License-Identifier: AGPL-3.0-only
"""Where called zombies may appear. One zombie whose chance to call is 1 is hurt by a player every 11 ticks and
pays nothing for a call, so every wound is one call. It neither walks nor is pushed. A called zombie is known by its callee charge.
Each row has the place and the light of the place. The whole loaded floor has one light, or none: 'dark' has the
night sky above it and 'roofed' stone. 'steps' has floors of several heights within and beyond reach.
"""
from probekit import field

CHARGE = "minecraft:reinforcement_caller_charge"


def prepare(context):
    levels = {f"data/field/predicate/light{n}.json": {"condition": "minecraft:location_check", "predicate": {"light": {"light": n}}}
              for n in range(16)}
    field.prepare(context, ("Pos", "Tags", "IsBaby", "attributes"), kinds=("zombie", "drowned", "zombified_piglin"),
                  selectors=('@e[type=!player,tag=!caller,tag=!seen,nbt={attributes:[{modifiers:[{id:"minecraft:reinforcement_callee_charge"}]}]}]',),
                  extra=(*(f"execute if predicate field:light{n} run data modify storage field:tmp r.light set value {n}" for n in range(16)),
                         "tag @s add seen", "tag @s add called"),
                  files=levels)


def run(context):
    s = context.server
    alice = s.join("alice")
    s.setup("tick rate 500", "difficulty hard", "effect give alice resistance infinite 4 true", "time set midnight")
    s.rules(mob_spawning=True)

    def trial(level=None, build=(), kind="zombie", player=(2.5, 0.5), hits=60,
              source="player_attack by alice", extra="", wait=0, mode="survival", fatal=False, again=False):
        s.setup("?kill @e[type=!player]", f"gamemode {mode} alice", f"tp alice {player[0]} -60 {player[1]}")
        for x in (-48, 8):
            for z in (-48, 8):
                s.setup(f"?fill {x} -60 {z} {x + 55} -52 {z + 55} air")
                if level:
                    s.setup(f"?fill {x} -58 {z} {x + 55} -58 {z + 55} light[level={level}]")
        s.setup(*build)
        aims = []
        alice.look(0, 0)
        s.step(5)
        caller = (f'summon {kind} 0.5 -60 0.5 {{attributes:[{{id:"minecraft:spawn_reinforcements",base:1.0}},'
                  '{id:"minecraft:knockback_resistance",base:1.0},{id:"minecraft:movement_speed",base:0.0},'
                  f'{{id:"minecraft:max_health",base:1000.0}}],Health:{1 if fatal else 1000}f,PersistenceRequired:1b,IsBaby:0b,'
                  f'Tags:["caller"]{extra}}}')
        s.setup("?kill @e[type=!player]", caller)
        if wait:
            s.step(wait)
        aims.append(s.ask("execute as @e[tag=caller] on target run data get entity @s Pos"))
        hurt = (f"?execute as @e[tag=caller] run damage @s 1 {source}",)
        free = (f"?attribute @e[tag=caller,limit=1] minecraft:spawn_reinforcements modifier remove {CHARGE}",
                "?kill @e[type=!player,tag=!caller,tag=called]")
        actions = {}
        for i in range(hits):
            actions[3 + 11 * i] = hurt
            if again:
                actions[5 + 11 * i] = tuple(line.replace(" 1 ", " 3 ") for line in hurt)
            actions[8 + 11 * i] = (*free, "?kill @e[tag=caller]", caller) if fatal else free
        result = field.measure(context, 11 * hits + 12, actions=actions)
        aims.append(s.ask("execute as @e[tag=caller] on target run data get entity @s Pos"))
        return {**result, "targets": aims}

    roof = [f"?fill {x} -54 {z} {x + 55} -54 {z + 55} stone" for x in (-48, 8) for z in (-48, 8)]
    context.case("dark", lambda: trial())
    context.case("roofed", lambda: trial(build=roof))
    for level in (2, 3, 4, 6, 9, 10, 11, 12, 15):
        context.case(f"light {level - 2} at the feet", lambda: trial(level, roof))
    context.case("without an attacker or a target", lambda: trial(build=roof, source="generic", mode="creative"))
    context.case("without an attacker, with a target", lambda: trial(build=roof, source="generic", wait=100))
    context.case("an attacker who is no target", lambda: trial(build=roof, mode="creative"))
    context.case("without a mind", lambda: trial(build=roof, extra=",NoAI:1b"))
    context.case("a fatal wound", lambda: trial(build=roof, fatal=True))
    context.case("a worse wound two turns later", lambda: trial(build=roof, again=True))
    context.case("player 12 blocks west", lambda: trial(build=roof, player=(-11.5, 0.5)))
    steps = [f"?fill {x} -60 -48 {x + 7} {y} 63 stone" for x, y in ((-40, -58), (-32, -56), (-24, -60), (16, -59), (24, -57), (32, -55))]
    context.case("steps", lambda: trial(build=steps))
    context.case("piglin in light 13", lambda: trial(15, roof, "zombified_piglin"))
    context.case("drowned on land", lambda: trial(build=roof, kind="drowned", hits=30))
    pool = [f"?fill {x} -60 {z} {x + 55} -59 {z + 55} water" for x in (-48, 8) for z in (-48, 8)]
    context.case("drowned in water", lambda: trial(build=(*roof, *pool), kind="drowned"))
    context.case("zombie in water", lambda: trial(build=(*roof, *pool)))
