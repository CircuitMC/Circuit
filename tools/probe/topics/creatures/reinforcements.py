# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718. One zombie whose chance to call for help is 1 takes one point of damage at a time, 11 ticks
apart, so each row of a trial is one call. A newcomer appears with its place, its target, its attributes
and gear; the caller's modifiers show the price. Controls: the other difficulties, no natural spawning,
light at the place, damage without an attacker, a caller without a target, and the other kinds.
A weak light keeps ordinary births out of the 40 blocks around the caller: compare the trial that is
never hurt.
"""
from probekit import field

KINDS = ("zombie", "husk", "drowned", "zombie_villager", "zombified_piglin")


def prepare(context):
    field.prepare(context, ("Pos", "UUID", "Health", "HurtTime", "IsBaby", "attributes", "PersistenceRequired", "CanPickUpLoot", *field.GEAR),
                  selectors=("@e[type=!player,tag=caller]", "@e[type=!player,tag=!caller,tag=!seen]"), targets=True, kinds=KINDS,
                  extra=("tag @s add seen",))


def run(context):
    s = context.server
    alice = s.join("alice")
    s.setup("tick rate 500", "gamemode survival alice", "effect give alice resistance infinite 4 true",
            "effect give alice fire_resistance infinite 0 true")
    chance = '{id:"minecraft:spawn_reinforcements",base:1.0}'
    health = '{id:"minecraft:max_health",base:1000.0}'

    def trial(kind="zombie", level="hard", spawning=True, lit=False, source="by alice", still=False, hits=12, base=True,
              far=False, type_="player_attack"):
        s.setup(f"?difficulty {level}", "?time set midnight")
        s.rules(mob_spawning=spawning)
        field.clear(s)
        s.setup(f"?fill -40 -58 -40 55 -58 55 light[level={15 if lit else 3}]")
        s.setup(f"tp alice {40.5 if far else 2.5} -60 0.5")
        alice.look(0, 0)
        s.step(3)
        s.setup("?kill @e[type=!player]")
        held = ",NoAI:1b" if still else ""
        attributes = f"[{chance},{health}]" if base else f"[{health}]"
        s.setup(f'summon {kind} 0.5 -60 0.5 {{attributes:{attributes},Health:1000f,PersistenceRequired:1b,'
                f'IsBaby:0b,Tags:["caller"]{held}}}')
        hurt = f"?execute as @e[tag=caller] run damage @s 1 {type_}" + (f" {source}" if source else "")
        actions = {3 + 11 * i: (hurt,) for i in range(hits)}
        return field.measure(context, 11 * max(hits, 12) + 8, actions=actions)

    for i in range(6):
        context.case(f"zombie hard run {i}", lambda: trial())
    context.case("never hurt", lambda: trial(hits=0))
    for level in ("easy", "normal"):
        context.case(f"zombie {level}", lambda: trial(level=level))
    context.case("no natural spawning", lambda: trial(spawning=False))
    context.case("in full light", lambda: trial(lit=True))
    context.case("without an attacker", lambda: trial(source="", type_="generic"))
    context.case("target without an attacker", lambda: trial(source="", type_="cactus"))
    context.case("without a mind", lambda: trial(still=True))
    context.case("attacker 40 blocks away", lambda: trial(far=True))
    context.case("usual chance", lambda: trial(base=False, hits=40))
    for kind in KINDS[1:]:
        for i in range(2):
            context.case(f"{kind} hard run {i}", lambda: trial(kind))
