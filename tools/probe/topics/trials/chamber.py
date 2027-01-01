# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 46, one generated chamber and four payouts per vault type. Keep the source coordinates.

Watch the original cage in place. Bob enters as the last live pack is killed. A second UUID
before the reward phase means quota and rewards can still grow. Compare lists after Bob
leaves, dies, reconnects and both players unload the room. No unload is inconclusive.
Clone unopened generated vaults to the same clear platform for each trial. Pending stacks
and the hand distinguish a wrong key, a repeat player and a blocked payout. If ejection
resumes, compare the next stack and remaining delay across restart, including both clients.
"""
from probekit import ProbeError, encounter

MOBS = "zombie husk skeleton stray bogged spider cave_spider silverfish slime breeze"


def prepare(context):
    at = "execute at @e[type=marker,tag=room,limit=1]"
    encounter.prepare(context, MOBS + " item experience_orb arrow breeze_wind_charge",
                      blocks={"vault": "8 90 8"},
                      checks={"loaded": "if loaded 8 90 8", "open": "if block 8 90 8 vault[vault_state=ejecting]"},
                      actions=[f"{at} run data modify {encounter.FRAME}.cage set from block ~ ~ ~",
                               *(f"{at} if data storage watch:log sweep run kill @e[type={kind},distance=..18]"
                                 for kind in MOBS.split())])


def run(context):
    server = context.server
    server.setup("place structure minecraft:trial_chambers 0 0 0")
    server.step(4)
    found = encounter.devices(server, "trial_spawner", "vault")
    vaults = {}
    cages = []
    for device in found:
        place = (device["x"], device["y"], device["z"])
        if device["id"] == "minecraft:vault":
            key = device.get("config", {}).get("key_item", {}).get("id", "")
            vaults.setdefault(key.removeprefix("minecraft:"), place)
        else:
            cages.append(place)
    if not cages:
        raise ProbeError("structure has no saved trial spawner")
    watch = encounter.Watch(context)
    server.setup("fill 1 89 1 15 89 15 stone", "tp alice 8.5 90 11.5", "tp bob 11.5 90 8.5",
                 "?effect give alice resistance infinite 4 true", "?effect give bob resistance infinite 4 true")
    server.step(10)

    def unlock(key, other, mode):
        if key not in vaults:
            raise ProbeError(f"no generated vault with {key}")
        pos = " ".join(map(str, vaults[key]))
        server.setup("?setblock 8 90 8 air", "?kill @e[type=item]", "?clear alice", "?clear bob",
                     f"clone {pos} {pos} 8 90 8")
        if mode != "empty":
            encounter.full(server, "alice")
        result = {"source": vaults[key], "active": watch.take(32)}

        def use(name, held, ticks):
            server.setup(f"item replace entity {name} weapon.mainhand with {held} 2")
            watch.players[name].use_on(8, 90, 8)
            return watch.take(ticks)

        result["wrong"] = use("alice", other, 20)
        result["unlock"] = use("alice", key, 16)
        chunks = []
        if mode in ("disconnect", "restart"):
            # The first decrease, with at least one stack still pending.
            counts = []
            for step in range(13):
                part = chunks[-1] if chunks else result["unlock"]
                counts.extend(len(f.get("vault", {}).get("server_data", {}).get("items_to_eject", []))
                              for f in part["frames"])
                if step == 12 or (max(counts) and counts[-1] < max(counts)):
                    break
                chunks.append(watch.take(4))
            result["between ejections"] = 0 < counts[-1] < max(counts)
            if result["between ejections"]:
                if mode == "restart":
                    watch.restart()
                else:
                    watch.leave("alice")
                    result["away"] = watch.take(30)
                    watch.join("alice")
        result["opening"] = chunks
        result["remaining"] = watch.take(240)
        result["repeat"] = use("alice", key, 20)
        result["other"] = use("bob", key, 240)
        return result

    keys = ("trial_key", "ominous_trial_key")
    for index, key in enumerate(keys):
        for mode in ("empty", "full", "disconnect", "restart"):
            context.case(f"{key} {mode}", lambda: unlock(key, keys[1 - index], mode))

    def chamber():
        # Choose the least crowded cage to avoid rewarding a nearby encounter by mistake.
        x, y, z = max(cages, key=lambda p: min((sum((i-j)**2 for i, j in zip(p, q)) for q in cages if p != q), default=0))
        pos = f"{x} {y} {z}"
        server.setup(f'summon marker {pos} {{Tags:["room"]}}',
                     f"?fill {x-1} {y-1} {z+2} {x+1} {y-1} {z+4} stone",
                     f"?fill {x-1} {y} {z+1} {x+1} {y+2} {z+4} air",
                     f"tp alice {x+.5} {y} {z+3.5}", "time set noon")
        server.rules(mob_spawning=True)
        result = {"source": pos, "first": watch.take(110)}
        frames = result["first"]["frames"]
        first = next((i for i, f in enumerate(frames) if f.get("cage", {}).get("registered_players")), None)
        if first is None:
            raise ProbeError("no registration in the generated chamber")
        result["until scan"] = watch.take((first - 1 - 110) % 20)
        server.setup(f"tp bob {x+1.5} {y} {z+3.5}", "data modify storage watch:log sweep set value 1b")
        result["arrival"] = watch.take(2)
        server.setup("data remove storage watch:log sweep")
        result["wave"] = watch.take(90)
        encounter.travel(watch, "bob", "the_nether", "0.5 110 0.5")
        result["dimension"] = watch.take(25)
        encounter.travel(watch, "bob", "overworld", f"{x+1.5} {y} {z+3.5}")
        server.setup("kill bob")
        result["death"] = watch.take(6, chat=True)
        watch.respawn("bob")
        watch.leave("bob")
        server.step(4)
        watch.join("bob")
        result["rejoin"] = watch.take(8)
        server.setup("forceload remove all", "tp alice 600.5 64 600.5", "tp bob 600.5 64 602.5")
        for client in watch.players.values():
            client.look(0, 0)
        result["away"] = watch.take(200)
        result["loaded"] = encounter.passed(server.ask(f"execute if loaded {pos}"))
        server.load(x-16, z-16, x+16, z+16)
        server.setup(f"tp alice {x+.5} {y} {z+3.5}", f"tp bob {x+1.5} {y} {z+3.5}",
                     "?effect give bob resistance infinite 4 true", "data modify storage watch:log sweep set value 1b")
        result["finish"] = [watch.take(200) for _ in range(4)]
        server.setup("data remove storage watch:log sweep")
        return result
    context.case("late player and returning room", chamber)
