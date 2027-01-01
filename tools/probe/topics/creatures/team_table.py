# SPDX-License-Identifier: AGPL-3.0-only
"""The collision rule of a team against its own and another team, for everything that could follow it.
Red has the rule of the case, blue has "always". Every place has one pair: "own" is red and red, "other" red and blue,
"reverse" blue and red. Compare "pushOwnTeam" with "pushOtherTeams"; "always" and "never" are the controls.
"still": two zombies. "boat": a boat against a zombie, the boat named first. "arrow": a flying arrow whose team is the first,
"shot": one whose owner is a zombie of the first team, for both the health of the target and the arrow.
"crowd": six zombies in one place with a limit of four, for who is hurt.
"player": a zombie beside a player of the first team, and "boat of a player": an empty boat beside that player.
Rows per trial: name of the body, then [turn, x, y, z, vx, vy, vz, health] of every turn where one changed.
"""
from probekit import field

STILL = "NoAI:1b,NoGravity:1b,Silent:1b,PersistenceRequired:1b"
RULES = ("always", "never", "pushOtherTeams", "pushOwnTeam")
PAIRS = {"own": ("red", "red"), "other": ("red", "blue"), "reverse": ("blue", "red"), "alone": ("red", None)}


def prepare(context):
    field.prepare(context, ("Pos", "Motion", "Health"), selectors=("@e[tag=subject]", "@a"))


def tracks(result):
    found = {}
    for row in result["rows"]:
        name = next((tag for tag in row.get("Tags", ()) if ":" not in tag and "_" in tag), "player")
        frame = [*row["Pos"], *row["Motion"], row.get("Health")]
        known = found.setdefault(name, [])
        if not known or known[-1][1:] != frame:
            known.append([row["t"], *frame])
    return found


def run(context):
    s = context.server
    alice = s.join("alice")
    s.setup("tick rate 500", "time set midnight", "difficulty normal", "?team add red", "?team add blue", "?team modify blue collisionRule always")

    def trial(rule, groups, ticks=8, cramming=0, actions=None):
        """A group is a list of (name, kind, offset, data, team)."""
        field.clear(s)
        s.setup(f"gamerule maxEntityCramming {cramming}", "team leave alice", "gamemode spectator alice", "tp alice 0.5 -56 0.5", f"?team modify red collisionRule {rule}")
        for i, group in enumerate(groups):
            x, z = -36 + 12 * (i % 6), -36 + 12 * (i // 6)
            for name, kind, (dx, dy, dz), data, team in group:
                s.setup(f'summon {kind} {x + .5 + dx} {-60 + dy} {z + .5 + dz} {{{data + "," if data else ""}Tags:["subject","{name}"]}}')
                if team:
                    s.setup(f"team join {team} @e[tag={name}]")
        return tracks(field.measure(context, ticks, actions=actions))

    for rule in RULES:
        groups = []
        for pair, (a, b) in PAIRS.items():
            groups += [[(f"still_{pair}_a", "zombie", (0, 0, 0), STILL, a), (f"still_{pair}_b", "zombie", (.2, 0, .1), STILL, b)],
                       [(f"boat_{pair}_a", "oak_boat", (0, 0, 0), "NoGravity:1b", a), (f"boat_{pair}_b", "zombie", (.6, 0, .2), STILL, b)],
                       [(f"arrow_{pair}_a", "arrow", (0, 1, 0), "NoGravity:1b,Motion:[1d,0d,0d],damage:2d", a), (f"arrow_{pair}_b", "zombie", (4, 0, 0), STILL, b)]]
        context.case(f"pairs {rule}", lambda: trial(rule, groups, 20))

        owned = {2: tuple(f"data modify entity @e[tag=shot_{pair}_a,limit=1] Owner set from entity @e[tag=shot_{pair}_o,limit=1] UUID" for pair in PAIRS) +
                 ("execute as @e[type=arrow,tag=subject] run data modify entity @s Motion set value [1d,0d,0d]",)}
        shots = [[(f"shot_{pair}_o", "zombie", (-3, 0, 0), STILL, a), (f"shot_{pair}_a", "arrow", (0, 1, 0), "NoGravity:1b,damage:2d", None),
                  (f"shot_{pair}_b", "zombie", (4, 0, 0), STILL, b)] for pair, (a, b) in PAIRS.items()]
        context.case(f"shots {rule}", lambda: trial(rule, shots, 24, actions=owned))

        crowds = [[(f"crowd_{pair}_{i}", "zombie", (0, 0, 0), STILL, a if i % 2 else b) for i in range(6)] for pair, (a, b) in PAIRS.items()]
        context.case(f"crowds {rule}", lambda: trial(rule, crowds, 100, 4))

        for pair, (a, b) in PAIRS.items():
            def beside():
                field.clear(s)
                s.setup(f"?team modify red collisionRule {rule}", "gamerule maxEntityCramming 0", "gamemode survival alice",
                        "?effect give alice resistance infinite 4 true", f"team join {a} alice", "tp alice 4.5 -60 4.5 0 0")
                s.step(8)
                s.setup(f'summon zombie 4.7 -60 4.6 {{{STILL},Tags:["subject","player_{pair}_b"]}}')
                if b:
                    s.setup(f"team join {b} @e[type=zombie]")
                first = tracks(field.measure(context, 8))
                s.setup("?kill @e[type=!player]", "tp alice 4.5 -60 4.5 0 0", "gamemode survival alice")
                s.step(8)
                s.setup(f'summon oak_boat 5.2 -60 4.7 {{NoGravity:1b,Tags:["subject","afloat_{pair}_b"]}}')
                if b:
                    s.setup(f"team join {b} @e[type=oak_boat]")
                return {"zombie": first, "boat": tracks(field.measure(context, 8))}
            context.case(f"player {rule} {pair}", beside)
    s.setup("?team remove red", "?team remove blue", "gamerule maxEntityCramming 24")
