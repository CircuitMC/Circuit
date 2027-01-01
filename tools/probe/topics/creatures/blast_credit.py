# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 43, eight blasts per head lineup, four per reflection order and TNT control.

A head alone but none in company implies competition. Reverse summon order at fixed places
to separate iteration from distance, then turn mob loot off. A changed fireball Owner, damage
source, kill statistics and XP distinguish redirect credit from the original shooter, even if
both die. Compare manually lit TNT with a redstone ignition for player kill credit.
"""
from probekit import ProbeError, encounter

VICTIMS = ("piglin", "zombie", "skeleton", "creeper")


def prepare(context):
    encounter.prepare(context, "piglin zombie skeleton creeper item experience_orb ghast fireball cow tnt")


def run(context):
    watch = encounter.Watch(context)
    server, alice = context.server, watch.players["alice"]
    server.rules(mob_griefing=False)
    server.setup("time set midnight", "gamemode spectator bob", "tp bob 4.5 -60 8.5",
                 "tp alice 8.5 -60 5.5", "effect give alice resistance infinite 4 true",
                 "?fill 0 -61 0 16 -61 16 obsidian")
    server.step(65)

    def heads(kinds):
        watch.clear()
        for kind in kinds:
            x, z = ((8, 9), (9, 8), (8, 7), (7, 8))[VICTIMS.index(kind)]
            server.setup(f'summon {kind} {x}.5 -60 {z}.5 {{NoAI:1b,Health:1f,Tags:["victim"]}}')
        server.setup('summon creeper 8.5 -60 8.5 {powered:1b,ignited:1b,Fuse:2s,NoAI:1b,Tags:["blast"]}')
        return watch.take(24)

    for loot in (False, True):
        server.rules(mob_loot=loot)
        for order in [*((k,) for k in VICTIMS), VICTIMS, VICTIMS[::-1]]:
            for n in range(8):
                context.case(f"loot {loot} {' '.join(order)} {n + 1}", lambda: heads(order))

    categories = context.reports.names("stat_type")
    custom = context.reports.names("custom_stat")

    known = {name: {} for name in watch.players}

    def stats():
        # A later request can contain just the counters that have changed.
        for name, client in watch.players.items():
            client.send("client_command", actionId="request_stats")
            replies = [p["entries"] for way, packet, p in client.rows() if way == "rx" and packet == "statistics"]
            if not replies:
                raise ProbeError(f"no statistics for {name}")
            for entries in replies:
                for row in entries:
                    kind = categories[row["categoryId"]]
                    if kind in ("killed", "killed_by", "custom"):
                        names = custom if kind == "custom" else watch.kinds
                        known[name][f"{kind}/{names[row['statisticId']]}"] = row["value"]
        return {name: dict(values) for name, values in known.items()}

    def tnt(lit):
        watch.clear("tp alice 8.5 -60 5.5 0 20", "summon cow 9.5 -60 8.5 {NoAI:1b,Health:1f}",
                    "item replace entity alice weapon.mainhand with flint_and_steel", "setblock 8 -60 8 tnt")
        before = stats()
        if lit:
            alice.use_on(8, -60, 8)
        else:
            server.setup("setblock 7 -60 8 redstone_block")
        result = watch.take(104)
        server.setup("?setblock 7 -60 8 air", "?setblock 8 -60 8 air")
        return {"before": before, "blast": result, "after": stats()}

    def reflect(first):
        watch.clear("tp alice 8.5 -60 5.5 0 0", "?clear alice", "gamemode survival bob",
                    "effect give bob instant_health 1 9", "tp bob 6.5 -60 10.5")
        ghast = "summon ghast 8.5 -60 13.5 {NoAI:1b,Health:1f,UUID:[I;1,2,3,4]}"
        # Reconnect changes the order in which the victims enter the entity list.
        if first:
            watch.leave("bob")
            server.setup(ghast)
            server.step(4)
            watch.join("bob")
        else:
            server.setup(ghast)
        server.step(65)
        server.setup("damage bob 18 generic")
        server.step(15)
        before = stats()
        server.setup("summon fireball 8.5 -58.4 7.5 {Owner:[I;1,2,3,4],Motion:[0d,0d,-0.2d],ExplosionPower:3b}")
        shot = watch.take(1)
        ids = [e["entityId"] for _, packet, e in shot["views"]["alice"]["events"]
               if packet == "spawn_entity" and e["type"] == "fireball"]
        if not ids:
            raise ProbeError("no fireball to reflect")
        alice.send("use_entity", target=ids[0], mouse=1, sneaking=False)
        result = watch.take(32, chat=True)
        watch.respawn("bob")
        return {"before": before, "shot": shot, "blast": result, "after": stats()}

    for n in range(4):
        for choice in (True, False):
            context.case(f"TNT by hand {choice} {n + 1}", lambda: tnt(choice))
    for n in range(4):
        for choice in (True, False):
            context.case(f"ghast first {choice} {n + 1}", lambda: reflect(choice))
