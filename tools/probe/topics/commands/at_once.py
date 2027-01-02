# SPDX-License-Identifier: AGPL-3.0-only
"""Whether a command sees what the command before it did. A client sends each group back to back:
in a frozen world, where nothing but the commands runs, and in a running one, where the game time
at both ends tells whether the group fell between two ticks. The frozen groups also list what the
client was told before the clock moved, and what each of the next steps added. Seed 1729.
"""
import re

from probekit import ProbeError
from probekit.client import simple
from probekit.scene import packets

KEEP = ("system_chat", "block_change", "multi_block_change", "spawn_entity", "entity_destroy", "entity_metadata", "set_passengers",
        "entity_teleport", "sync_entity_position", "position", "respawn", "set_slot", "set_player_inventory", "update_health",
        "entity_effect", "entity_status", "tile_entity_data", "damage_event", "death_combat_event", "update_time")
PIG = "@e[type=pig,limit=1]"
GROUPS = {
    "a block is there": ["setblock 8 64 8 stone", "execute if block 8 64 8 stone", "setblock 8 64 8 gold_block",
                         "execute if block 8 64 8 stone", "execute if block 8 64 8 gold_block"],
    "an area is there": ["fill 4 64 4 6 64 6 stone", "clone 4 64 4 6 64 6 4 66 4", "execute if blocks 4 64 4 6 64 6 4 66 4 all",
                         "fill 4 66 4 6 66 6 air replace stone"],
    "a chest and its contents": ["setblock 8 64 8 chest", "item replace block 8 64 8 container.3 with diamond 5", "data get block 8 64 8 Items",
                                 "data modify block 8 64 8 Items[0].count set value 7", "data get block 8 64 8 Items[0].count"],
    "what rests on a block": ["setblock 8 64 8 stone", "setblock 8 65 8 torch", "setblock 8 64 8 air", "execute if block 8 65 8 torch",
                              "execute if block 8 65 8 air", "execute if entity @e[type=item]", "data get entity @e[type=item,limit=1] Item"],
    "redstone": ["setblock 8 64 8 redstone_wire", "setblock 9 64 8 redstone_lamp", "setblock 8 64 9 repeater[facing=north]", "setblock 7 64 8 redstone_block",
                 "execute if block 8 64 8 redstone_wire[power=15]", "execute if block 9 64 8 redstone_lamp[lit=true]",
                 "execute if block 8 64 9 repeater[powered=true]"],
    "a piston": ["setblock 8 64 8 piston[facing=up]", "setblock 7 64 8 redstone_block", "execute if block 8 64 8 piston[extended=true]",
                 "execute if block 8 65 8 piston_head"],
    "sand": ["setblock 8 68 8 sand", "execute if block 8 68 8 sand", "execute if entity @e[type=falling_block]"],
    "water": ["setblock 8 64 8 water", "execute if block 9 64 8 water", "execute if block 8 64 8 water"],
    "a broken block": ["setblock 8 64 8 stone", "setblock 8 64 8 air destroy", "execute if entity @e[type=item]",
                       "data get entity @e[type=item,limit=1] Item.id"],
    "a creature": ["summon pig 8 64 8 {NoAI:1b}", f"execute if entity {PIG}", f"data get entity {PIG} Pos", f"tp {PIG} 10 64 10",
                   f"data get entity {PIG} Pos", f"damage {PIG} 3", f"data get entity {PIG} Health", f"tag {PIG} add seen",
                   "execute if entity @e[tag=seen]"],
    "a killed creature": ["summon pig 8 64 8 {NoAI:1b}", f"kill {PIG}", f"execute if entity {PIG}", f"data get entity {PIG} Health"],
    "a killed stack": ["summon item 8 64 8 {Item:{id:\"minecraft:apple\",count:1}}", "execute if entity @e[type=item]", "kill @e[type=item]",
                       "execute if entity @e[type=item]"],
    "a rider": ["summon oak_boat 8 64 8", "summon pig 8 64 9 {NoAI:1b}", f"ride {PIG} mount @e[type=oak_boat,limit=1]",
                "execute on passengers run say rides", "execute as @e[type=oak_boat] on passengers run data get entity @s Pos",
                f"ride {PIG} dismount", f"data get entity {PIG} Pos"],
    "an inventory": ["give alice diamond 5", "clear alice diamond 0", "data get entity alice Inventory", "item replace entity alice hotbar.4 with apple 3",
                     "execute if items entity alice hotbar.4 apple", "clear alice", "data get entity alice Inventory"],
    "an effect": ["effect give alice speed 100 1", "data get entity alice active_effects[0].amplifier", "effect clear alice",
                  "data get entity alice active_effects"],
    "a player elsewhere": ["tp alice 12 64 12", "data get entity alice Pos", "execute at alice run setblock ~ ~-1 ~ gold_block",
                           "execute if block 12 63 12 gold_block"],
    "a player in another level": ["execute in the_nether run tp alice 0.5 100 0.5", "data get entity alice Dimension",
                                  "execute in overworld run tp alice 8.5 64 2.5", "data get entity alice Dimension", "data get entity alice Pos"],
    "a hurt player": ["damage alice 4", "data get entity alice Health", "effect give alice instant_health", "data get entity alice Health"],
    "a forced chunk": ["forceload add 400 400", "execute if loaded 400 0 400", "setblock 400 64 400 stone", "forceload remove 400 400"],
    "the time of day": ["time set 1000", "time query daytime", "time add 5", "time query daytime", "time query gametime"],
    "a step between": ["setblock 8 68 8 sand", "tick step 1", "execute if block 8 68 8 sand", "time query gametime"],
}


def run(context):
    s = context.server
    s.setup("tick rate 20", "fill 0 63 0 15 63 15 stone")
    alice = s.join("alice")
    s.setup("op alice", "tp alice 8.5 64 2.5 0 0")
    s.step(40)
    last = s.game_time

    def clear():
        s.setup("?kill @e[type=!player]", "?fill 0 64 0 15 70 15 air", "?fill 0 63 0 15 63 15 stone", "?clear alice",
                "?effect clear alice", "tp alice 8.5 64 2.5 0 0", "time set 0")
        s.step(25)
        s.setup("?kill @e[type=!player]")
        s.step(2)
        alice.rows()

    def send(commands):
        alice.batch(*(["chat_command", {"command": command}] for command in commands))

    def heard():
        """Answers with their arguments; `packets` keeps the key alone."""
        rows, result = alice.rows(), []
        words = iter([simple(params["content"]) for kind, packet, params in rows if kind == "rx" and packet == "system_chat"])
        for row in packets(context, rows, KEEP):
            if row[0] == "system_chat":
                row = ["told", next(words)]
                if row[1].get("translate") == "chat.type.admin":
                    continue   # the console steps the clock
            result.append(row)
        return result

    def game_time(words):
        found = re.fullmatch(r"\D*(\d+)\D*", str(words.get("with"))) if words.get("translate") == "commands.time.query" else None
        if not found:
            raise ProbeError(f"no game time in {words}")
        return int(found[1])

    def still(commands):
        clear()
        start = last()
        send(commands)
        result = {"at once": heard(), "moved": last() - start}
        for turn in range(1, 5):
            s.step()
            result[f"step {turn}"] = heard()
        return result

    def moving(commands):
        clear()
        s.setup("tick unfreeze")
        try:
            for _ in range(8):
                send(["time query gametime", *commands, "time query gametime"])
                told = [row[1] for row in heard() if row[0] == "told"]
                if game_time(told[0]) == game_time(told[-1]):
                    return told[1:-1]
                clear_running()
            return {"never within one tick": told}
        finally:
            s.setup("tick freeze")

    def clear_running():
        s.setup("?kill @e[type=!player]", "?fill 0 64 0 15 70 15 air", "?clear alice", "?effect clear alice", "tp alice 8.5 64 2.5 0 0")
        s.answers(["seed"] * 3)

    for name, commands in GROUPS.items():
        context.case(f"frozen: {name}", lambda: still(commands))
    for name, commands in GROUPS.items():
        if name not in ("a step between", "the time of day"):
            context.case(f"running: {name}", lambda: moving(commands))
