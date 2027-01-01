# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718, four natural primes or bites per interruption. Stop on the first priming sound plus
nine turns, or the first player hurt animation. Compare the next attack or explosion with the
unbroken course. A fresh full countdown indicates reset. A short delay with a new target suggests
a retained timer independent of target memory. Record actual time across startup and both dimensions.
"""
from probekit import field, journeys, population


def prepare(context):
    field.prepare(context, (*field.BODY, "Fuse", "ignited", "DeathTime", "PortalCooldown"),
                  selectors=("@e[tag=subject]", "alice"), events=True, targets=True,
                  extra=("execute if dimension minecraft:the_nether run data modify storage field:tmp r.nether set value 1b",))


def run(context):
    s = context.server

    def pair():
        alice, bob = s.join("alice"), s.join("bob")
        s.setup("tick rate 500", "time set midnight", "?gamemode survival alice", "?gamemode spectator bob",
                "?tag alice add player", "effect give alice resistance infinite 3 true", "effect give alice saturation infinite 0 true",
                "tp alice 0.5 -60 0.5", "tp bob 4.5 -58 2.5")
        return alice, bob

    alice, bob = pair()
    population.load(s, journeys.NETHER, -16, -16, 3, 3)
    s.setup("?execute in minecraft:the_nether run fill -8 64 -8 8 71 8 air",
            "execute in minecraft:the_nether run fill -8 64 -8 8 64 8 stone")

    def one(kind, how):
        nonlocal alice, bob
        field.clear(s)
        s.setup("tp alice 0.5 -60 0.5", "tp bob 4.5 -58 2.5", "effect give alice instant_health 1 6 true")
        s.step(12)
        details = ",ExplosionRadius:0b" if kind == "creeper" else ""
        begin = f'summon {kind} 0.5 -60 2 {{Tags:["subject"],PersistenceRequired:1b{details}}}'

        def signal(events):
            if kind == "creeper":
                return any("creeper.primed" in str(details) for _, _, details in events)
            return any(packet in ("hurt_animation", "damage_event") and params.get("entityId") == alice.entity
                       or "player.hurt" in str(params) for _, packet, params in events)

        start = field.measure(context, 160, viewers=(bob,), actions={0: (begin,)}, until=signal, subject=True)
        result = {"approach": start}
        if not start["triggered"]:
            return result
        if kind == "creeper":
            result["to ten"] = field.measure(context, 9, viewers=(bob,))
        time = s.game_time()
        if how == "unload":
            result["leaving"] = journeys.unload(context, [(alice, "0.5 -60 0.5"), (bob, "4.5 -58 2.5")])
        elif how == "restart":
            s.setup("forceload remove all")
            s.stop()
            if s.kind == "circuit":
                s.operator = None
            s.start()
            s.freeze()
            s.rules(**context.data["rules"])
            s.load(*context.data["world"]["load"])
            alice, bob = pair()
        elif how == "dimension":
            s.setup("execute in minecraft:the_nether run tp @e[tag=subject] 0.5 65 2",
                    "execute in minecraft:the_nether run tp alice 0.5 65 0.5",
                    "execute in minecraft:the_nether run tp bob 4.5 67 2.5")
        result["gap"] = s.game_time() - time
        result["transition"] = field.packets(context, bob.rows())
        result["return"] = field.measure(context, 100, viewers=(bob,))
        if how == "dimension":
            result["crossed"] = journeys.crossed(result["return"])
            s.setup("execute in minecraft:overworld run tp alice 0.5 -60 0.5",
                    "execute in minecraft:overworld run tp bob 4.5 -58 2.5")
        return result

    for kind in ("creeper", "spider"):
        for how in ("none", "unload", "dimension", "restart"):
            for i in range(4):
                context.case(f"{kind} {how} {i}", lambda: one(kind, how))
