# SPDX-License-Identifier: AGPL-3.0-only
"""A fresh central island for each probe. Keep the observed fight owner and actual portal height."""
from . import ProbeError, encounter, nbt

BOSS = "@e[type=ender_dragon,limit=1]"
END = "execute in the_end run "


def prepare(context):
    encounter.prepare(context, "ender_dragon end_crystal dragon_fireball area_effect_cloud arrow item experience_orb "
                      "cow oak_boat ender_pearl",
                      checks={"center": "in the_end if loaded 0 70 0", "edge": "in the_end if loaded 96 75 0"})


def saved(server):
    if server.kind == "circuit":
        return {}
    server.setup("save-all flush")
    return nbt.read(server.world / "level.dat")["Data"].get("DragonFight", {})


def portal(server):
    if pos := saved(server).get("ExitPortalLocation"):
        return pos
    for y in range(100, 0, -1):
        if encounter.passed(server.ask(END + f"execute if block 3 {y} 0 bedrock")):
            return [0, y, 0]
    raise ProbeError("no exit fountain")


def enter(watch):
    server = watch.server
    for name in watch.players:
        if name == "cara":
            server.setup("gamemode spectator cara")
        else:
            server.setup(f"attribute {name} max_health base set 1000", f"effect give {name} instant_health 1 10")
    server.step(4)
    watch.discard()
    for i, name in enumerate(watch.players):
        server.setup(END + f"tp {name} {8*i + 5}.5 80 4.5")
        if server.version.can("player_loaded_packet"):
            watch.players[name].send("player_loaded")
    runs = []
    for _ in range(6):
        runs.append(watch.take(100))
        if runs[-1]["frames"][-1].get("ender_dragon"):
            break
    else:
        raise ProbeError("no first dragon within 600 ticks")
    x, y, z = portal(server)
    server.setup(END + f"tp alice {x+4.5} {y+1} {z+.5}", END + f"tp bob {x-3.5} {y+1} {z+.5}")
    return {"entry": runs, "fight": saved(server), "portal": [x, y, z]}


def arrow(watch, power):
    owner = encounter.uuid(watch.server, "alice")
    watch.server.setup(f"execute at {BOSS} run summon arrow ~ ~3.5 ~ "
                       f"{{Owner:{owner},Motion:[0d,-2d,0d],damage:{power}d}}")


def kill(watch, leave=False):
    server = watch.server
    result = {"before": saved(server), "flight": []}
    # One great blow by command removes the dragon without its death. An arrow of alice ends a weak one.
    server.setup(f"data modify entity {BOSS} Health set value 2f")
    for n in range(30):
        part = watch.take(32)
        result["flight"].append(part)
        dragons = part["frames"][-1].get("ender_dragon", [])
        if not dragons:
            seen = [(f["time"], {k: d.get(k) for k in ("Pos", "Health", "DragonPhase", "DragonDeathTime", "Motion")})
                    for p in result["flight"] for f in p["frames"] for d in f.get("ender_dragon", [])]
            raise ProbeError(f"dragon vanished before the death animation: {part['frames'][-1]['time']} {seen[-3:]}")
        boss = dragons[0]
        if boss.get("DragonDeathTime", 0) > 0 or boss.get("Health", 1) <= 0:
            break
        if n % 4 == 0 and boss.get("Health", 0) > 1:
            arrow(watch, 1000)
    else:
        raise ProbeError("no lethal hit within 960 ticks")
    if leave:
        server.setup(f"execute at {BOSS} run forceload add ~ ~")
        for name in list(watch.players):
            watch.leave(name)
    result["death"] = watch.take(215)
    result["after"] = saved(server)
    if leave:
        watch.restart()
        watch.join("alice")
        result["login"] = watch.take(140)
    x, y, z = portal(server)
    result["portal"] = encounter.passed(server.ask(END + f"execute if block {x+1} {y} {z} end_portal"))
    result["egg"] = encounter.passed(server.ask(END + f"execute if block {x} {y+4} {z} dragon_egg"))
    if server.kind == "official":
        result["gateways"] = encounter.devices(server, "end_gateway", dimension="DIM1")
        result["fight"] = saved(server)
    return result
