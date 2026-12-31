# SPDX-License-Identifier: AGPL-3.0-only
"""Creatures and a player in a wither rose, and what stands or lies where a wither has killed.

A creature is sampled after every tick of a frozen clock: 60 ticks in the rose and 60 after it is gone. A player's own
turns go on under a frozen clock, so a player's value is what the client was sent and not a count of ticks."""
import re

PLAYER = "alice"
FAR = "60.5 -60 60.5"
ROSE = "@e[type=item,nbt={Item:{id:\"minecraft:wither_rose\"}},limit=1]"


def run(context):
    server = context.server
    client = server.join(PLAYER)
    server.step(2)
    server.setup("time set midnight", "gamerule naturalRegeneration false")

    def read(target, path):
        for line in server.ask(f"data get entity {target} {path}".strip()):
            if match := re.search(r"entity data: (.*)$", line):
                return match.group(1)
        return None

    def clear(difficulty="normal"):
        server.setup("?kill @e[type=!player]")
        server.step(21)
        server.setup("?kill @e[type=!player]", f"?difficulty {difficulty}", f"gamemode creative {PLAYER}", f"tp {PLAYER} {FAR}",
                     "?gamerule mobGriefing true", "?gamerule doMobLoot true", f"?effect clear {PLAYER}",
                     "?fill 0 -60 0 16 -56 16 air", "?fill 0 -61 0 16 -61 16 grass_block")
        server.step(1)

    def duration(text):
        """(amplifier, duration) of the wither effect in a list of effects."""
        for part in re.findall(r"\{[^{}]*\}", text or ""):
            if "minecraft:wither" in part:
                level, left = re.search(r"amplifier: (\d+)", part), re.search(r"duration: (-?\d+)", part)
                return [int(level.group(1)) if level else 0, int(left.group(1))]
        return None

    def who(case):
        clear()
        kinds = case["kinds"]
        cells = {kind: (index % 9 * 10 + 5, index // 9 * 10 + 5) for index, kind in enumerate(kinds)}
        server.answers([f"summon {kind} {x}.5 -60 {z}.5 {{NoAI:1b,PersistenceRequired:1b,Size:3,Tags:[\"v_{kind}\"]}}"
                        for kind, (x, z) in cells.items()])
        server.step(1)
        server.setup(*(f"setblock {x} -60 {z} wither_rose" for x, z in cells.values()))
        server.step(2)
        found = {}
        for kind in kinds:
            text = read(f"@e[tag=v_{kind},limit=1]", "")
            found[kind] = "not there" if text is None else "withers" if duration(text) else "nothing"
        return found

    def watch(case):
        clear(case["difficulty"])
        data = ",".join(filter(None, ["NoAI:1b,PersistenceRequired:1b,Tags:[\"v\"]", case.get("data")]))
        server.setup(f"summon {case['kind']} 8.5 -60 8.5 {{{data}}}")
        server.step(1)
        if case.get("effect"):
            server.setup(f"effect give @e[tag=v] {case['effect']}")
        server.setup("setblock 8 -60 8 wither_rose")
        target, samples, first = "@e[tag=v,limit=1]", [], None
        for tick in range(120):
            if tick == 60:
                server.setup("setblock 8 -60 8 air")
            server.step(1)
            effects = read(target, "active_effects")
            if tick == 0:
                first = effects
            samples.append([read(target, "Health"), duration(effects), read(target, "HurtTime")])
        return {"first": first, "samples": samples}

    def player(case):
        clear(case["difficulty"])
        server.setup(f"effect give {PLAYER} instant_health 1 9")
        server.step(3)
        server.setup(f"gamemode {case['mode']} {PLAYER}", f"?effect clear {PLAYER}")
        if case.get("wounded"):
            server.setup(f"damage {PLAYER} 17 generic")
            server.step(15)
        if case.get("effect"):
            server.setup(f"effect give {PLAYER} {case['effect']}")
        server.setup("setblock 8 -60 8 wither_rose")
        client.rows()
        server.setup(f"tp {PLAYER} 8.5 -60 8.5")
        server.step(70)
        rows = client.rows()
        effects = [params for _, packet, params in rows if packet == "entity_effect" and params.get("entityId") == client.entity]
        health = [params["health"] for _, packet, params in rows if packet == "update_health"]
        value = {"effect": effects[0] if effects else None, "durations": sorted({effect["duration"] for effect in effects}),
                 "health": [new for old, new in zip([None, *health], health) if new != old],
                 "damage types": sorted({params["sourceTypeId"] for _, packet, params in rows if packet == "damage_event"
                                         and params.get("entityId") == client.entity}),
                 "deaths": [params for _, packet, params in rows if packet == "death_combat_event"]}
        if case.get("wounded"):
            client.send("client_command", actionId=0)
            client.rows()
            server.step(5)
        return value

    def kill(case):
        clear()
        kind = case.get("kind", "cow")
        server.setup(f"?fill 6 -61 6 10 -61 10 {case['under']}", f"?gamerule mobGriefing {str(case.get('griefing', True)).lower()}",
                     f"?gamerule doMobLoot {str(case.get('loot', True)).lower()}")
        if case.get("in"):
            server.setup(f"setblock 8 -60 8 {case['in']}")
        server.setup(f"summon {case.get('killer', 'wither')} 14.5 -60 14.5 {{NoAI:1b,PersistenceRequired:1b,Tags:[\"by\"]}}")
        server.setup("summon zombie 14.5 -60 2.5 {NoAI:1b,PersistenceRequired:1b,Tags:[\"other\"]}")
        if kind == "player":
            server.setup(f"effect give {PLAYER} instant_health 1 9", f"gamemode survival {PLAYER}", f"tp {PLAYER} 8.5 -60 8.5")
            client.rows()
            target = PLAYER
        else:
            server.setup(f"summon {kind} 8.5 -60 8.5 {{NoAI:1b,PersistenceRequired:1b,Tags:[\"v\"]}}")
            target = "@e[tag=v,limit=1]"
        server.step(2)
        names = {"v": target, "w": "@e[tag=by,limit=1]", "z": "@e[tag=other,limit=1]"}
        for blow in case.get("blows", [f"damage v 1000 {case.get('cause', 'mob_attack')} by w"]):
            if isinstance(blow, int):
                server.step(blow)
            else:
                server.ask(" ".join(names.get(word, word) for word in blow.split()))

        def state():
            rose = "Test passed" in " ".join(server.ask("execute if block 8 -60 8 wither_rose"))
            item = {path: read(ROSE, path) for path in ("Pos", "PickupDelay", "Age")}
            # The push is random; its shape is not.
            push = [float(part.strip(" d")) for part in (read(ROSE, "Motion") or "[]").strip("[]").split(",") if part.strip()]
            return {"rose": rose, "item": item if item["Pos"] else None,
                    "push": push and [abs(push[0]) <= 0.1, push[1], abs(push[2]) <= 0.1]}
        value = {"at once": state()}
        server.step(1)
        later = state()
        value["a tick later"] = {"rose": later["rose"], "item": later["item"] is not None}
        if kind == "player":
            client.send("client_command", actionId=0)
            client.rows()
            server.step(5)
        return value

    def skull(case):
        """A skull that a wither has shot at a creature, whose blast follows the wound."""
        clear()
        server.setup(f"?gamerule mobGriefing {str(case.get('griefing', True)).lower()}", "?gamerule doMobLoot false",
                     "summon wither 14.5 -60 14.5 {NoAI:1b,PersistenceRequired:1b,UUID:[I;1,2,3,4]}",
                     f"summon {case['kind']} 8.5 -60 8.5 {{NoAI:1b,PersistenceRequired:1b,Tags:[\"v\"]}}")
        server.step(2)
        server.setup("summon wither_skull 5.5 -59.8 8.5 {Motion:[0.6d,0d,0d],Owner:[I;1,2,3,4]}")
        rows = []
        for _ in range(case["ticks"]):
            server.step(1)
            seen = {"health": read("@e[tag=v,limit=1]", "Health"),
                    "rose": "Test passed" in " ".join(server.ask("execute if block 8 -60 8 wither_rose")),
                    "item": read(ROSE, "Pos") is not None}
            if not rows or rows[-1] != seen:
                rows.append(seen)
        return rows

    actions = {"who": who, "watch": watch, "player": player, "kill": kill, "skull": skull}
    for case in ({**context.data["defaults"], **case} for case in context.data["cases"]):
        context.case(case["name"], lambda: actions[case["do"]](case))
