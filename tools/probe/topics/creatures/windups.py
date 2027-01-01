# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718. Eight starts per attack and intervention. Time the last turn from the observed
beam status, charge sound or casting preparation, checking offsets against uninterrupted releases.
For a diving phantom use the first close approach. A cancelled hit with continuing animation
separates damage eligibility from recovery. Vex targets after their actual summoner enters a portal
test ownership across dimensions. No cue before timeout is a missed trial, never a cancellation.
"""
from probekit import field, journeys


def prepare(context):
    field.prepare(context, (*field.BODY, "Brain", "SpellTicks", "LifeTicks", "Owner", "PortalCooldown"),
                  selectors=("@e[tag=subject]", "alice", "@e[type=vex]", "@e[type=evoker_fangs]"),
                  kinds=("player", "vex", "evoker_fangs"), events=True, targets=True,
                  extra=("execute if dimension minecraft:the_nether run data modify storage field:tmp r.nether set value 1b",))


def run(context):
    s = context.server
    s.join("alice")
    bob = s.join("bob")
    s.setup("tick rate 500", "time set midnight", "gamemode spectator bob", "tag alice add player",
            "effect give alice saturation infinite 0 true", "attribute alice max_health base set 200")
    journeys.portal(s)

    def attack(kind, interruption):
        field.clear(s)
        s.setup("?gamemode survival alice", "tp alice 0.5 -60 0.5", "tp bob 4.5 -57 3.5",
                "effect give alice instant_health 1 8 true", "?fill -4 -60 -5 10 -54 5 air")
        if kind == "guardian":
            # Keep the pool away from the portal used by the next species.
            s.setup("fill 10 -60 -5 10 -60 5 glass", "fill 7 -60 -1 9 -60 1 water")
        if kind == "warden":
            s.setup("fill 6 -60 -2 6 -56 2 stone")
        s.step(3)
        at = "5.5 -47 0.5" if kind == "phantom" else "8.5 -60 0.5"
        start = [f'summon {kind} {at} {{Tags:["subject"],PersistenceRequired:1b}}']
        if kind == "warden":
            start.append("damage @e[tag=subject,limit=1] 1 player_attack by alice")

        def signal(name, value):
            if kind == "guardian":
                return name == "entity_status" and value.get("entityStatus") == 21
            sound = "warden.sonic_charge" if kind == "warden" else "evoker.prepare_"
            return sound in str(value.get("sound"))

        def cue(events):
            if kind == "phantom":
                return field.passed(s, "entity @e[type=phantom,x=0.5,y=-59,z=0.5,distance=..2.5]")
            return any(signal(name, value) for _, name, value in events)

        before = field.measure(context, 360 if kind in ("warden", "phantom") else 120, actions={0: start},
                               viewers=(bob,), until=cue, stride=1 if kind == "phantom" else 10, subject=True)
        if not before["triggered"]:
            return {"before": before}
        # Count from the packet's own turn, even when several turns were read together.
        first = before["ticks"] if kind == "phantom" else next(t for t, n, p in before["bob"] if signal(n, p))
        offset = first + {"guardian": 79, "warden": 34, "evoker": 19, "phantom": 0}[kind] - before["ticks"]
        actions = {}
        if interruption == "spectator":
            actions = {offset: ("gamemode spectator alice",), offset + 10: ("gamemode survival alice",)}
        elif interruption == "owner":
            actions = {offset + 6: ("tp @e[tag=subject] 12.5 -60 0.5",)}
        after = field.measure(context, offset + 100, actions=actions, viewers=(bob,))
        result = {"before": before, "cue": first, "offset": offset, "after": after}
        if interruption == "owner":
            result["summoned"] = any(row.get("kind") == "vex" and row["t"] < offset + 6 for row in after["rows"])
            result["crossed"] = journeys.crossed(after)
        return result

    for kind in ("guardian", "evoker", "warden", "phantom"):
        for action in (("none", "spectator", "owner") if kind == "evoker" else ("none", "spectator")):
            for i in range(8):
                context.case(f"{kind} {action} run {i}", lambda: attack(kind, action))
