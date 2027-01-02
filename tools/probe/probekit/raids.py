# SPDX-License-Identifier: AGPL-3.0-only
"""A claimed bed at 8 -60 8. Start raids by entering the village, never by inventing an id."""
from . import ProbeError, nbt
from .merchants import resident
from .scenes import BODY, bed, entity, value

PACKETS = BODY + ("boss_bar", "boss_event", "respawn", "title_text", "title_subtitle")
TYPES = ("pillager", "vindicator", "evoker", "witch", "ravager")
MEMBER = "UUID Pos Health RaidId Wave PatrolLeader CanJoinRaid Passengers Tags equipment HandItems ArmorItems active_effects"
ORIGIN = "raid_omen_position"


def village(stage, difficulty):
    server = stage.server
    server.rules(disable_raids=True)
    stage.setup("?kill @e[type=!player]", "?effect clear alice", f"?difficulty {difficulty}",
                "time set 6000", "gamemode survival alice", "execute in overworld run tp alice 112.5 -60 8.5",
                "effect give alice resistance infinite 4 true", "effect give alice saturation infinite 0 true")
    server.step(40)
    server.rules(disable_raids=False)
    stage.setup("?kill @e[type=!player]", "?fill 5 -60 5 11 -57 11 stone", "fill 6 -60 6 10 -58 10 air", *bed(8, 8))
    who = stage.summon("villager", 8.5, -60, 7.5, "Invulnerable:1b," + resident("none"))
    server.step(400)
    before = entity(server, who, "Brain Pos")
    if not before or "minecraft:home" not in before.get("Brain", {}).get("memories", {}):
        raise ProbeError("the bed was not claimed")
    stage.take()
    return before


def enter(stage, level):
    stage.setup(f"effect give alice bad_omen 300 {level-1} true")
    stage.server.step(3)
    outside = effects(stage.server)
    stage.setup("tp alice 12.5 -60 8.5")
    stage.players["alice"].look(90, 0)
    stage.server.step(5)
    return {"outside": outside, "inside": effects(stage.server), "view": stage.take()}


def effects(server):
    if server.kind == "circuit":
        # It does not know in which order the release lists several effects.
        found = {key: value(server.ask(f"data get entity alice {key}")) for key in (ORIGIN, "Dimension", "Pos")}
        rows = [value(server.ask(f'data get entity alice active_effects[{{id:"minecraft:{name}"}}]'))
                for name in ("saturation", "resistance", "bad_omen", "raid_omen", "hero_of_the_village")]
        return {"active_effects": [row for row in rows if row] or None, **found}
    return {key: value(reply) for key, reply in zip(("active_effects", ORIGIN, "Dimension", "Pos"), server.answers(
        [f"data get entity alice {key}" for key in ("active_effects", ORIGIN, "Dimension", "Pos")], asking=True))}


def remaining(observation):
    return next((e["duration"] for e in observation["inside"]["active_effects"] or [] if e["id"] == "minecraft:raid_omen"), None)


def saved(server):
    """Both recorded Anvil layouts store the level data here. The live observations stand on their own."""
    server.setup("save-all flush")
    path = server.world / server.version.path("raids")
    return nbt.read(path)["data"] if path.is_file() else None
