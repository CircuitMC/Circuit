# SPDX-License-Identifier: AGPL-3.0-only
"""One blow per row, 25 turns after the last. Every answer is deterministic.

Each case is a damage type. Its rows name the guard, the attacker and the difficulty and
give the health and absorption left, the exhaustion and the wear of the four pieces. A row
equal to the bare one shows that the guard does not work against that type. Health of zero
means the command killed Alice. "amounts" repeats one armored blow at many strengths.
"cooldown" strikes twice at several distances. "levels" gives Resistance, Protection and
the specific protections at each level.
"""
from probekit.survival import Trial, enchant, respawn

TYPES = ("arrow", "bad_respawn_point", "cactus", "campfire", "cramming", "dragon_breath", "drown", "dry_out", "ender_pearl",
         "explosion", "fall", "falling_anvil", "falling_block", "falling_stalactite", "fireball", "fireworks", "fly_into_wall",
         "freeze", "generic", "generic_kill", "hot_floor", "in_fire", "in_wall", "indirect_magic", "lava", "lightning_bolt",
         "mace_smash", "magic", "mob_attack", "mob_attack_no_aggro", "mob_projectile", "on_fire", "out_of_world",
         "outside_border", "player_attack", "player_explosion", "sonic_boom", "spit", "stalagmite", "starve", "sting",
         "sweet_berry_bush", "thorns", "thrown", "trident", "unattributed_fireball", "wind_charge", "wither", "wither_skull")
PIECES = (("head", "helmet"), ("chest", "chestplate"), ("legs", "leggings"), ("feet", "boots"))


def run(context):
    server = context.server
    trial = Trial(context, "alice", rate=200)
    alice = trial.players["alice"]
    modern = context.version.can("equipment_field")
    server.setup("gamerule naturalRegeneration false", "time set midnight",
                 "summon zombie 4.5 -60 4.5 {NoAI:1b,PersistenceRequired:1b,Tags:[\"z\"]}",
                 "summon armor_stand 6.5 -60 4.5 {Tags:[\"a\"]}")

    def suit(material, enchantment=None, level=1, pieces=PIECES):
        extra = f"[{enchant(context.version, enchantment, level)}]" if enchantment else ""
        return [f"item replace entity alice armor.{slot} with {material}_{part}{extra}" for slot, part in pieces]

    def wear():
        rows = []
        if modern:
            worn = trial.data("alice", ("equipment",), ("equipment",))["equipment"] or {}
            for slot, _ in PIECES:
                rows.append(worn.get(slot, {}).get("components", {}).get("minecraft:damage", 0) if slot in worn else None)
        else:
            worn = {s["Slot"]: s for s in trial.data("alice", ("Inventory",))["Inventory"]}
            for number in (103, 102, 101, 100):
                rows.append(worn[number].get("components", {}).get("minecraft:damage", 0) if number in worn else None)
        return rows

    def blow(kind, amount, setup=(), source="", difficulty="normal", armored=False, again=()):
        server.setup("?clear alice", "?effect clear alice", f"?difficulty {difficulty}", "tp alice 0.5 -60 0.5 0 0",
                     "effect give alice instant_health 1 9", "effect give alice saturation 1 9")
        server.step(25)
        server.setup("?effect clear alice", *setup)
        server.step(1)
        before = trial.data("alice", ("foodExhaustionLevel",))["foodExhaustionLevel"]
        lines = server.ask(f"damage alice {amount} {kind} {source}".strip())
        for wait, more in again:
            if wait:
                server.step(wait)
            lines += server.ask(f"damage alice {more} {kind} {source}".strip())
        found = trial.data("alice", ("Health", "AbsorptionAmount", "foodExhaustionLevel"))
        row = [lines[0][:60], found["Health"], found["AbsorptionAmount"], round(found["foodExhaustionLevel"] - before, 5)]
        if armored:
            row.append(wear())
        if found["Health"] <= 0:
            respawn(alice)
            server.step(3)
        return row

    def sort(kind):
        plain = {"bare": (), "resistance": ("effect give alice resistance 60 1",),
                 "fire resistance": ("effect give alice fire_resistance 60",),
                 "absorption": ("effect give alice absorption 60 1",)}
        rows = {key: blow(kind, 7, setup) for key, setup in plain.items()}
        rows["diamond"] = blow(kind, 7, suit("diamond"), armored=True)
        for key in ("protection", "fire_protection", "blast_protection", "projectile_protection", "feather_falling"):
            parts = PIECES if key != "feather_falling" else PIECES[3:]
            rows[key] = blow(kind, 7, suit("leather", key, 2, parts), armored=True)
        for level in ("peaceful", "easy", "hard"):
            rows[level] = blow(kind, 7, difficulty=level)
        for level in ("peaceful", "easy", "normal", "hard"):
            rows["zombie " + level] = blow(kind, 7, source="by @e[tag=z,limit=1]", difficulty=level)
        rows["small easy zombie"] = blow(kind, 1, source="by @e[tag=z,limit=1]", difficulty="easy")
        rows["armor stand hard"] = blow(kind, 7, source="by @e[tag=a,limit=1]", difficulty="hard")
        return rows

    for kind in TYPES:
        context.case(f"type {kind}", lambda: sort(kind))

    def amounts(material):
        return [[amount, *blow("player_attack", amount, suit(material), armored=True)]
                for amount in (.1, .5, 1, 2, 3.9, 4, 7.5, 8, 12, 19, 25, 30, 40, 60)]

    for material in ("leather", "golden", "chainmail", "iron", "diamond", "netherite"):
        context.case(f"amounts {material}", lambda: amounts(material))

    def cooldown():
        return [[first, second, wait, *blow("player_attack", first, again=((wait, second),))]
                for first, second in ((4, 4), (4, 7), (7, 4)) for wait in (0, 1, 8, 9, 10, 11, 19, 20)]

    context.case("cooldown", cooldown)
    context.case("cooldown with armor", lambda: [[wait, *blow("player_attack", 5, suit("iron"), armored=True, again=((wait, 9),))]
                                                 for wait in (0, 9, 10, 11)])
    context.case("resistance levels", lambda: [[level, *blow("generic", 13, (f"effect give alice resistance 60 {level}",))]
                                               for level in (0, 1, 2, 3, 4, 5, 9)])

    def level(key, kind, steps):
        return [[step, *blow(kind, 15, suit("leather", key, step))] for step in steps]

    for key, kind in (("protection", "player_attack"), ("protection", "fall"), ("protection", "magic"),
                      ("fire_protection", "in_fire"), ("blast_protection", "explosion"),
                      ("projectile_protection", "arrow"), ("feather_falling", "fall")):
        context.case(f"levels {key} {kind}", lambda: level(key, kind, (1, 2, 3, 4, 5, 10)))

