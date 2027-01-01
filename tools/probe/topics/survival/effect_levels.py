# SPDX-License-Identifier: AGPL-3.0-only
"""One player, every effect in the registry. The world is stopped, one row is one turn.

Rows are kept only when a value other than the clock of the effect changed. Periodic
effects are deterministic, so compare the turns of their pulses. The attribute list shows
which attribute an effect moves, the packets what the client learns of it.
"""
from probekit import ProbeError
from probekit.survival import Trial, respawn

READ = ("Health", "AbsorptionAmount", "foodLevel", "foodSaturationLevel", "foodExhaustionLevel", "Air")
ATTRIBUTES = ("max_health", "max_absorption", "movement_speed", "attack_damage", "attack_speed", "luck", "safe_fall_distance",
              "jump_strength", "gravity")
PERIODIC = {"regeneration", "poison", "wither", "hunger", "saturation", "instant_health", "instant_damage"}


def run(context):
    server = context.server
    trial = Trial(context, "alice", "bob", rate=100)
    alice = trial.players["alice"]
    server.setup("gamerule naturalRegeneration false", "tp bob 5.5 -60 5.5")

    def clean(harm=10):
        if trial.data("alice", ("Health",))["Health"] <= 0:
            respawn(alice)
        server.setup("?effect clear alice", "?clear alice", "effect give alice instant_health 1 9",
                     "effect give alice saturation 1 9", "tp alice 0.5 -60 0.5")
        server.step(25)
        if harm:
            server.setup(f"damage alice {harm} generic")
        server.step(12)
        trial.events()

    def seen(name):
        return [[key, {k: v for k, v in packet.items() if k != "metadata"}] for key, packet in trial.events(name, extra=(
            "entity_update_attributes",))[name] if key in ("entity_effect", "remove_entity_effect", "update_health",
                                                          "entity_update_attributes", "damage_event", "sound_effect")]

    def course(name, amplifier, seconds, turns, harm=10):
        clean(harm)
        server.setup(f"?effect give alice {name} {seconds} {amplifier}")
        rows, last = [], None
        for turn in range(turns):
            now = list(trial.data("alice", READ).values())
            if now != last:
                rows.append([turn, *now])
            last = now
            if now[0] <= 0:
                break
            server.step(1)
        return rows

    def still(name, amplifier):
        clean()
        server.setup(f"?effect give alice {name} 2 {amplifier}")
        server.step(2)
        row = {"values": {key: server.ask(f"attribute alice {key} get")[0].split(" is ")[-1] for key in ATTRIBUTES},
               **trial.data("alice", ("active_effects", "Health", "AbsorptionAmount"), ("active_effects",)),
               "alice": seen("alice"), "bob": seen("bob")}
        server.step(45)
        return {**row, "ended": {key: server.ask(f"attribute alice {key} get")[0].split(" is ")[-1] for key in ATTRIBUTES},
                "after": trial.data("alice", ("Health", "AbsorptionAmount")), "last": seen("alice"), "last bob": seen("bob")}

    names = sorted(name.removeprefix("minecraft:") for name in trial.effects.values()) if isinstance(trial.effects, dict) \
        else sorted(name.removeprefix("minecraft:") for name in trial.effects)
    if not names:
        raise ProbeError("no effects")
    for name in names:
        if name in PERIODIC:
            for amplifier in (0, 1, 2, 3, 4, 5, 6, 31, 32, 127, 128, 255):
                context.case(f"{name} {amplifier}", lambda: course(name, amplifier, 6, 125 if amplifier < 4 else 40,
                                                                   15 if name != "poison" and name != "wither" else 0))
        else:
            for amplifier in (0, 1, 4, 255):
                context.case(f"{name} {amplifier}", lambda: still(name, amplifier))

    def layers(*given):
        """Equal effects on top of each other, then their end."""
        clean(0)
        rows = []
        for amplifier, seconds in given:
            answer = server.ask(f"effect give alice absorption {seconds} {amplifier}")
            server.step(1)
            rows.append([answer, *trial.data("alice", ("active_effects", "AbsorptionAmount"), ("active_effects",)).values()])
        for _ in range(8):
            server.step(20)
            rows.append([*trial.data("alice", ("active_effects", "AbsorptionAmount"), ("active_effects",)).values()])
        return rows

    context.case("layers stronger and shorter", lambda: layers((0, 7), (2, 3)))
    context.case("layers weaker and longer", lambda: layers((2, 3), (0, 7)))
    context.case("layers weaker and shorter", lambda: layers((2, 5), (0, 2)))
    context.case("layers equal and longer", lambda: layers((1, 2), (1, 6)))
    context.case("layers of three", lambda: layers((0, 7), (1, 5), (2, 2)))

    def drained(amplifier, hits):
        clean(0)
        server.setup(f"effect give alice absorption 30 {amplifier}")
        rows = []
        for amount in hits:
            server.setup(f"damage alice {amount} generic")
            rows.append([amount, *trial.data("alice", ("Health", "AbsorptionAmount")).values()])
            server.step(21)
        server.setup("effect clear alice absorption")
        server.step(1)
        return [*rows, list(trial.data("alice", ("Health", "AbsorptionAmount")).values())]

    context.case("absorption 1 under hits", lambda: drained(1, (3, 3, 5, 1)))
    context.case("absorption 0 under fractions", lambda: drained(0, (.5, 1.25, 3)))
