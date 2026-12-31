# SPDX-License-Identifier: AGPL-3.0-only
"""The attackers a creature holds after `damage ... by <player>`. Newer versions save them; older ones show only the
time of the last hit and, by the orbs of a death, whether a player gets its reward."""
import re

from probekit import ProbeError

FIELDS = ("Health", "HurtByTimestamp", "last_hurt_by_player", "last_hurt_by_player_memory_time", "last_hurt_by_mob",
          "ticks_since_last_hurt_by_mob")


def run(context):
    server = context.server
    players = {name: server.join(name) for name in ("alice", "bob")}
    server.step(2)
    # Undead burn by day, which would be a wound of its own.
    server.setup("time set midnight", "gamemode survival alice", "gamemode survival bob", "tp alice 8.5 -60 8.5", "tp bob 9.5 -60 8.5",
                 "effect give alice resistance infinite 4", "effect give bob resistance infinite 4")
    owners = {}
    for name in players:
        text = server.ask(f"data get entity {name} UUID")[0]
        owners[re.search(r"\[I;([^\]]*)\]", text).group(1).replace(" ", "")] = name

    def victim(kind):
        return f"@e[type={kind},limit=1]"

    def read(kind):
        """The remembered attackers, times relative to the creature's own first hit where the version saves a stamp."""
        lines = [line for line in server.ask(f"data get entity {victim(kind)}") if "data: " in line]
        if not lines:
            return None
        found = {}
        for field in FIELDS:
            match = re.search(rf"\b{field}: (\[I;[^\]]*\]|[^,}}]*)", lines[0])
            if match:
                value = match.group(1)
                found[field] = owners.get(value[3:-1].replace(" ", ""), value) if value.startswith("[I;") else value
        return found

    def one(kind, case):
        server.setup("?kill @e[type=!player]")
        server.step(1)
        server.setup("?kill @e[type=!player]")
        server.setup("tp alice 8.5 -60 8.5", "tp bob 9.5 -60 8.5")
        for client in players.values():
            client.rows()
        server.setup(f"summon {kind} 8.5 -60 10.5 {{NoAI:1b,PersistenceRequired:1b,Health:20f}}")
        server.step(20)
        value = {"before": read(kind)}
        if case["hit"]:
            client = players[case["hit"]]
            spawned = [params["entityId"] for _, packet, params in client.rows() if packet == "spawn_entity"]
            if not spawned:
                raise ProbeError("the creature never appeared")
            client.send("use_entity", target=spawned[-1], mouse=1, sneaking=False)
            client.rows()
            server.step(1)
            value["hit"] = read(kind)
        if case["wait"] > 1:
            server.step(case["wait"] - 1)
        value["reply"] = server.ask(f"damage {victim(kind)} {case['damage']}")
        value["at once"] = read(kind)
        server.step(1)
        value["a tick later"] = read(kind)
        if case.get("then"):
            server.step(case["then"])
            value["then"] = read(kind)
        if case.get("kill"):
            # Far enough away that nobody collects the orbs.
            server.setup("tp alice 28.5 -60 28.5", "tp bob 28.5 -60 28.5", f"damage {victim(kind)} 1000 generic_kill")
            server.step(25)
            orbs = [line for line in server.ask("execute as @e[type=experience_orb] run data get entity @s Value") if "data: " in line]
            value["orbs"] = bool(orbs)
        return value

    for case in context.data["cases"]:
        context.case(case["name"], lambda: one(case["kind"], case))
