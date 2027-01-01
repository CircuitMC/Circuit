# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 1, one first fight, twelve 120-tick opportunities after the crystals fall.

Compare damage with the recovery steps while crystals stand and after each removal. Phase,
projectile, health, bottle and both players' damage streams separate strafe, perch, breath,
arrow rejection and contact. A phase never entered remains open. Check who sees each bar
change. After the last disconnect compare XP Value times Count, portal, egg and gateways
with the saved victory flags. A consumed gateway without its block is a distinct loss.
"""
from probekit import end, encounter
from probekit.end import prepare


def run(context):
    server = context.server
    watch = encounter.Watch(context)
    entry = {}
    context.case("first entry", lambda: entry.setdefault("fight", end.enter(watch)))

    def hit():
        server.setup(f"?damage {end.BOSS} 40 player_attack by alice")
        end.arrow(watch, 4)
        result = {"healing": watch.take(180)}
        server.setup(f"execute at {end.BOSS} run damage @e[type=end_crystal,sort=nearest,limit=1] 1 player_attack by alice")
        result["nearest"] = watch.take(120)
        server.setup("?execute as @e[type=end_crystal] run damage @s 1 player_attack by alice")
        result["rest"] = watch.take(100)
        return result

    context.case("healing and loss", hit)

    def combat():
        result = []
        for n in range(12):
            interval = watch.take(120)
            result.append(interval)
            dragon = interval["frames"][-1].get("ender_dragon")
            if not dragon:
                break
            if n % 3 == 0 or dragon[0].get("DragonPhase") in (5, 6, 7):
                end.arrow(watch, 3)
            if n == 2 or dragon[0].get("DragonPhase") in (5, 6, 7):
                server.setup("item replace entity alice weapon.mainhand with diamond_sword",
                             f"execute at {end.BOSS} run tp alice ~ ~1 ~2")
                view = watch.take(0)
                result.append(view)
                seen = [v["entityId"] for part in entry.get("fight", {}).get("entry", []) + result
                        for _, k, v, *_ in part["views"]["alice"]["events"]
                        if k == "spawn_entity" and v["type"] == "ender_dragon"]
                if seen:
                    watch.players["alice"].send("use_entity", target=seen[-1] + 3, mouse=1, sneaking=False)
            if interval["frames"][-1].get("area_effect_cloud"):
                server.setup("item replace entity bob weapon.mainhand with glass_bottle",
                             "execute at @e[type=area_effect_cloud,limit=1] run tp bob ~ ~ ~")
                watch.players["bob"].use(0, 0)
        result.append(watch.take(10))
        return result
    context.case("flight and perching", combat)
    context.case("last player leaves", lambda: end.kill(watch, leave=True))
