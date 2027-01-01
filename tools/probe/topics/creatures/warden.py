# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 45. What a warden does to one player and what another one sees of it.

`called` rings a shrieker until a warden comes: compare the warning level of each ring, the darkness, the
ticks from the last ring to the body and the poses on its way up. `struck` and `walled` summon a warden that
is already out. An arrow names its enemy; the wall leaves only the shout. Count ticks from a pose to the
damage and between two attacks, never where it walks. `calm` has nobody near: the age at which the digging
begins and ends. A named one must stay.
"""
from probekit import encounter


def prepare(context):
    encounter.prepare(context, "warden item experience_orb", blocks={"shrieker": "8 -60 8"})


def run(context):
    watch = encounter.Watch(context)
    server = context.server

    def reset(alice="8.5 -60 11.5"):
        server.setup("?gamemode spectator bob", "?gamemode survival alice", "?clear alice", "?effect clear alice",
                     "?effect give alice resistance infinite 2 true", "?effect give alice instant_health 1 10 true")
        watch.clear("?fill -8 -60 -8 40 -52 24 air", f"tp alice {alice} 180 0", "tp bob 8.5 -50 20.5 180 40")

    def brief(part):
        """The brain and the anger of every tick are large: keep what changes."""
        last = None
        for frame in part["frames"]:
            for one in frame.get("warden", []):
                kept = {key: one.get(key) for key in ("Pos", "Rotation", "Motion", "Health", "HurtTime", "OnGround", "PersistenceRequired",
                                                       "anger", "listener")}
                kept["memories"] = one.get("Brain", {}).get("memories")
                one.clear()
                one.update({k: v for k, v in kept.items() if last is None or v != last.get(k)})
                last = kept
        return part

    def called():
        reset()
        server.setup("setblock 8 -60 8 sculk_shrieker[can_summon=true]")
        server.step(2)
        rings = []
        for _ in range(5):
            server.setup("tp alice 8.5 -59.5 8.5 180 0")
            rings.append(brief(watch.take(30)))
            server.setup("tp alice 8.5 -60 11.5 180 0")
            rings.append(brief(watch.take(200)))
            rings.append(encounter.data(server, "entity alice warden_spawn_tracker"))
            if any(frame.get("warden") for frame in rings[-2]["frames"]):
                break
        rings.append(brief(watch.take(160)))
        return rings
    context.case("called", called)

    def struck():
        reset("20.5 -60 8.5")
        server.setup("summon warden 8.5 -60 8.5 {PersistenceRequired:1b}", "item replace entity alice weapon.mainhand with diamond_sword")
        result = [brief(watch.take(40))]
        server.setup("damage @e[type=warden,limit=1] 4 player_attack by alice")
        for _ in range(4):
            result.append(brief(watch.take(80)))
        server.setup("tp alice 200 -60 8.5")
        result.append(brief(watch.take(120)))
        return result
    context.case("struck", struck)

    def walled(distance):
        reset(f"{8.5 + distance} -60 8.5")
        server.setup("fill 10 -60 4 10 -50 13 obsidian", "fill 4 -60 4 4 -50 13 obsidian", "fill 4 -60 4 10 -50 4 obsidian",
                     "fill 4 -60 13 10 -50 13 obsidian",
                     "summon warden 7.5 -60 8.5 {PersistenceRequired:1b}")
        result = [brief(watch.take(20))]
        server.setup("damage @e[type=warden,limit=1] 4 player_attack by alice")
        for _ in range(3):
            result.append(brief(watch.take(120)))
        return result
    for distance in (8, 14, 19):
        context.case(f"walled at {distance}", lambda: walled(distance))

    def shield():
        reset("12.5 -60 8.5")
        server.setup("item replace entity alice weapon.offhand with shield", "tp alice 12.5 -60 8.5 90 0",
                     "summon warden 8.5 -60 8.5 {PersistenceRequired:1b}")
        server.step(2)
        watch.players["alice"].use(1, 1)
        result = [brief(watch.take(10))]
        server.setup("damage @e[type=warden,limit=1] 4 player_attack by alice")
        result.append(brief(watch.take(160)))
        return result
    context.case("shield", shield)

    def calm(data):
        reset("400 -60 8.5")
        server.setup("tp bob 400 -50 8.5", f"summon warden 8.5 -60 8.5 {data}")
        return [brief(watch.take(1100)), brief(watch.take(400))]
    context.case("calm", lambda: calm("{}"))
    context.case("calm and named", lambda: calm('{CustomName:\'"Deep"\'}' if str(context.version) == "1.21.4" else '{CustomName:"Deep"}'))

    def death():
        reset()
        server.setup("summon warden 8.5 -60 8.5", "damage @e[type=warden,limit=1] 1000 player_attack by alice")
        return brief(watch.take(40))
    context.case("death", death)
