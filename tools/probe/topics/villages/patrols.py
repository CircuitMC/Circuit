# SPDX-License-Identifier: AGPL-3.0-only
"""The claimed bed is in section zero. Check actual loaded columns, not a presumed view
radius. Compare spawn ticks against the player's section and a restart halfway through
a wait. The saved trader delay and chance separate a clock reset from a missed roll.
After a player-credited kill follow destinations, banner ownership, loose items and the
bottle amplifier. A quiet interval is censored, never a refusal. Seed 503, three 20000-tick
day-six windows at each of four distances, two restarts, three occupied dimensions.
"""
from probekit import nbt
from probekit.merchants import resident
from probekit.scenes import Scene, bed, check, entities, entity, history, journal, restart, value

STATE = "UUID Pos PatrolLeader Patrolling PatrolTarget patrol_target HandItems ArmorItems equipment"


def prepare(context):
    journal(context, {"survivor": ("@e[type=pillager,limit=1]", STATE), "drop": ("@e[type=item,limit=1]", "Item Pos")})
    context.server.pack("road", {
        "function_tag:minecraft/tick.json": {"values": ["road:tick"]},
        "function:road/tick.mcfunction": "\n".join(f"execute as @e[type={kind},tag=!listed] run function road:add"
                                                  for kind in ("pillager", "wandering_trader", "trader_llama")) + "\n",
        "function:road/add.mcfunction": "\n".join([
            "tag @s add listed", "data modify storage road:log e append value {}",
            "execute store result storage road:log e[-1].t int 1 run time query gametime",
            *(f"data modify storage road:log e[-1].{k} set from entity @s {k}" for k in
              ("UUID", "Pos", "PatrolLeader", "patrol_target", "PatrolTarget", "DespawnDelay", "Strength"))]) + "\n"})


def run(context):
    server = context.server
    stage = Scene(context, "alice", "bob", "eve")
    stage.setup("time set 126000", "gamemode creative alice", "gamemode creative bob", "gamemode creative eve",
                "execute in the_nether run forceload add 0 0", "execute in the_end run forceload add 100 0", *bed(8, 8))
    villager = stage.summon("villager", 8.5, -60, 7.5, "Invulnerable:1b," + resident("none"))
    server.step(400)
    stage.setup("execute in the_nether run tp bob 5.5 100 5.5", "execute in the_end run tp eve 100.5 60 0.5")
    server.rules(mob_spawning=True, patrol_spawning=True, trader_spawning=True)

    def clocks():
        server.setup("save-all flush")
        path = server.world / "level.dat"
        data = nbt.read(path)["Data"] if path.is_file() else {}
        return [server.game_time(), {k: v for k, v in data.items() if "trader" in k.lower() or "patrol" in k.lower()}]

    def window(x, interrupt):
        stage.setup(f"tp alice {x+.5} -60 8.5", "?kill @e[type=pillager]", "?kill @e[type=item]",
                    "?data remove storage road:log e")
        stage.players["alice"].look(0, 0)
        server.step(10)
        result = {"home": entity(server, villager, "Pos Brain"), "start": clocks(), "groups": [],
                  "columns": [[dx, dz, check(server, f"loaded {x+dx} -60 {8+dz}")] for d in (32, 48, 64, 80, 96)
                              for dx, dz in ((-d, 0), (d, 0), (0, -d), (0, d), (d, d), (-d, -d), (-d, d), (d, -d))]}
        for part in range(100):
            if interrupt and part == 50:
                before = clocks()
                result["restart"] = [before, restart(stage), clocks()]
            server.step(200)
            if not check(server, "entity @e[type=pillager,nbt={PatrolLeader:1b}]"):
                continue
            group = {"before": entities(server, "@e[type=pillager]", STATE)}
            stage.setup("damage @e[type=pillager,nbt={PatrolLeader:1b},limit=1] 1000 minecraft:player_attack by alice")
            server.step()
            group["ground"] = entities(server, "@e[type=item]", "Item Pos")
            group["follow"] = history(server, 400)
            group["after"] = entities(server, "@e[type=pillager]", STATE)
            group["left"] = entities(server, "@e[type=item]", "Item Pos")
            result["groups"].append(group)
            stage.setup("?kill @e[type=pillager]", "?kill @e[type=item]")
        result["arrivals"] = value(server.ask("data get storage road:log e")) or []
        result["end"] = clocks()
        return result

    for i in range(3):
        for x in (8, 40, 56, 104):
            context.case(f"section {x//16} window {i}", lambda: window(x, i == 1 and x in (40, 104)))
