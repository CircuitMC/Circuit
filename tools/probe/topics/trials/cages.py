# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 49. Six fixed destinations, 64 weighted starts, eight mixed pairs per kind and
biome, 16 hand throws and 64 fixed impacts per egg. Use plain eggs and parents where
variant components are absent. Check hand consumption before counting attempts.

Separate rejection (delay and no mob), obstruction and implicit loading with Pos and loaded.
Moving spawns reveal whether the cart or initial cage anchors the range. Frequencies measure
weights. Compare spawner, parent and offspring variants with egg stacks, the saved entity and
Bob's later metadata to separate biome selection, inheritance and explicit item overrides.
"""
from probekit import ProbeError, encounter


def prepare(context):
    encounter.prepare(context, "cow pig chicken egg item spawner_minecart", blocks={"cage": "8 -60 8"},
                      checks={"distant": "if loaded 200 -60 8"})


def run(context):
    watch = encounter.Watch(context)
    server, alice = context.server, watch.players["alice"]
    variants = context.version.can("farm_variants")
    server.setup("time set noon", "gamemode spectator bob", "tp bob 12.5 -59 8.5", "tp alice 8.5 -60 11.5",
                 "fill -8 -61 -8 31 -61 31 grass_block")
    settings = "Delay:0s,SpawnRange:2s,SpawnCount:1s,MinSpawnDelay:10s,MaxSpawnDelay:11s"

    def reset():
        watch.clear("?fill 0 -60 0 30 -56 16 air", "?clear alice", "tp alice 8.5 -60 11.5 180 0")

    def cage(x, blocked=False, cart=False, kind="pig"):
        reset()
        if blocked:
            server.setup(f"setblock {x} -60 8 stone")
        pos = f",Pos:[{x}.5d,-60d,8.5d]" if x else ""
        spec = f'{{{settings},SpawnData:{{entity:{{id:"minecraft:{kind}"{pos}}}}}}}'
        if cart:
            server.setup("fill 2 -60 8 29 -60 8 rail[shape=east_west]",
                         "summon spawner_minecart 8.5 -59.9 8.5 {Motion:[0.35d,0d,0d]," + spec[1:])
        else:
            server.setup(f"setblock 8 -60 8 spawner{spec}")
        return watch.take(36)

    for place, solid in ((10, False), (15, False), (15, True), (200, False)):
        context.case(f"target {place} occupied {solid}", lambda: cage(place, solid))
    for place in (0, 15):
        context.case(f"moving target {place}", lambda: cage(place, cart=True))

    def weighted():
        reset()
        server.setup("setblock 8 -60 8 spawner{" + settings + ',SpawnPotentials:['
                     '{weight:1,data:{entity:{id:"minecraft:pig"}}},{weight:3,data:{entity:{id:"minecraft:cow"}}}]}')
        return watch.take(8)

    for n in range(64):
        context.case(f"weighted {n + 1}", weighted)

    def breed(kind, food):
        reset()
        result = {}
        for x, variant in ((8, "cold"), (9, "warm")):
            component = f'[{kind}/variant="minecraft:{variant}"]' if variants else ""
            server.setup(f"item replace entity alice weapon.mainhand with {kind}_spawn_egg{component}")
            alice.use_on(x, -61, 8, cursor=(.5, 1., .5))
            result[variant] = watch.take(2)
        parents = [row[2]["entityId"] for part in result.values() for row in part["views"]["alice"]["events"]
                   if row[1] == "spawn_entity" and row[2]["type"] == kind]
        if len(parents) != 2:
            raise ProbeError("expected two parents")
        server.setup("tp alice 8.5 -60 10.5 180 0", f"item replace entity alice weapon.mainhand with {food} 2")
        server.step(2)
        for target in parents:
            alice.send("use_entity", target=target, mouse=0, hand=0, sneaking=False)
        if kind == "chicken":
            server.setup("execute as @e[type=chicken] run data merge entity @s {EggLayTime:10}")
        result["family"] = watch.take(140)
        return result

    def throws(egg):
        reset()
        server.setup(f"item replace entity alice weapon.mainhand with {egg} 16")
        hand = []
        for _ in range(16):
            alice.use(180, 65)
            hand.append(watch.take(6))
        reset()
        server.setup(*(f'summon egg {x}.5 -58 {z}.5 {{Motion:[0d,-1d,0d],Item:{{id:"minecraft:{egg}",count:1}}}}'
                       for x in range(2, 18, 2) for z in range(1, 17, 2)))
        return {"hand": hand, "fixed": watch.take(12), "saved": encounter.saved_entities(server, "chicken")}

    for biome in ("desert", "snowy_plains"):
        server.setup(f"fillbiome 0 -64 0 31 -48 19 {biome}")
        for kind, food in (("cow", "wheat"), ("chicken", "wheat_seeds"), ("pig", "carrot")):
            context.case(f"{biome} {kind} cage", lambda: cage(0, kind=kind))
            watch.leave("bob")
            for n in range(8):
                context.case(f"{biome} {kind} family {n + 1}", lambda: breed(kind, food))
            watch.join("bob")
            context.case(f"{biome} {kind} late viewer", lambda: {"login": watch.take(20),
                                                                "saved": encounter.saved_entities(server, kind, "item")})
        for egg in (("egg", "blue_egg", "brown_egg") if variants else ("egg",)):
            context.case(f"{biome} {egg}", lambda: throws(egg))
