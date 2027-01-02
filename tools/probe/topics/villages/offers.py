# SPDX-License-Identifier: AGPL-3.0-only
"""Offers are drawn when a villager is first asked for them, and reading its data asks. Many villagers without a mind are
read and removed again. A row is an offer without its count of emeralds or enchantment, with the range of what was seen:
{offer: [how often, fewest and most of the first price, ... of the second, ... of the result, enchantments with their prices]}
"""
from probekit import snbt
from probekit.stage import FLOOR

JOBS = ("armorer", "butcher", "cartographer", "cleric", "farmer", "fisherman", "fletcher", "leatherworker", "librarian", "mason", "shepherd", "toolsmith", "weaponsmith")
BIOMES = ("desert", "jungle", "plains", "savanna", "snow", "swamp", "taiga")
# Times more villagers where there are more than twenty goods for two places.
WIDE = {("fletcher", 5): 10, ("mason", 4): 5, ("shepherd", 2): 5, ("shepherd", 3): 5, ("shepherd", 4): 10}
LIVE = {"minecraft:stored_enchantments", "minecraft:enchantments"}


def run(context, jobs=JOBS, biomes=("plains",), times=60):
    server = context.server

    def sample(command, count):
        found = {}
        for _ in range(count // 20):
            commands = []
            for number in range(20):
                commands += [command, "data get entity @e[tag=seller,limit=1] Offers.Recipes", "kill @e[tag=seller]"]
            for answer in server.answers(commands, asking=True)[1::3]:
                offers = snbt.answer(answer, [])
                add(found, offers)
        return {key: [row[0], *row[1:4], *([dict(sorted(row[4].items()))] if row[4] else [])] for key, row in sorted(found.items())}

    def add(found, offers):
        for offer in offers:
            names, counts, magic = [], [], []
            for role in ("buy", "buyB", "sell"):
                stack = offer.get(role)
                if not stack:
                    counts.append(None)
                    continue
                components = stack.get("components", {})
                for key in LIVE & components.keys():
                    levels = components[key].get("levels", components[key])
                    magic += [f"{name.removeprefix('minecraft:')} {level}" for name, level in sorted(levels.items()) if name != "show_in_tooltip"]
                rest = sorted(f"{key.removeprefix('minecraft:')}" + (f"={components[key]}" if key in ("minecraft:potion_contents", "minecraft:suspicious_stew_effects") else "")
                              for key in components if key not in LIVE)
                names.append(f"{role} {stack['id'].removeprefix('minecraft:')}" + (f" {rest}" if rest else ""))
                counts.append(stack["count"])
            key = "; ".join(names) + f"; uses {offer.get('maxUses', 'absent')}, xp {offer.get('xp', 'absent')}, price {round(offer.get('priceMultiplier', 0), 3)}" + ("" if offer.get("rewardExp", 1) else ", no experience")
            row = found.setdefault(key, [0, *([[count, count] if count else None for count in counts]), {}])
            row[0] += 1
            for at, count in enumerate(counts):
                if count:
                    row[at + 1] = [min(row[at + 1][0], count), max(row[at + 1][1], count)]
            if magic:
                name, price = " + ".join(magic), counts[0]
                low, high = row[4].get(name, [price, price])
                row[4][name] = [min(low, price), max(high, price)]

    for job in jobs:
        for level in range(1, 6):
            for biome in biomes:
                many = times * WIDE.get((job, level), 5 if job == "librarian" else 1)
                context.case(f"{job} {level} {biome}", lambda: sample(
                    f'summon villager 0.5 {FLOOR} 0.5 {{NoAI:1b,Silent:1b,Tags:["seller"],Xp:300,VillagerData:{{profession:"minecraft:{job}",level:{level},type:"minecraft:{biome}"}}}}', many))
    # These depend on the biome everywhere, and maps need a structure to point at.
    if len(biomes) == 1:
        for job, level in (("fisherman", 5), ("fletcher", 1), ("cartographer", 2), ("cartographer", 3), ("cartographer", 5)):
            for biome in BIOMES:
                if biome not in biomes:
                    context.case(f"{job} {level} {biome}", lambda: sample(
                        f'summon villager 0.5 {FLOOR} 0.5 {{NoAI:1b,Silent:1b,Tags:["seller"],Xp:300,VillagerData:{{profession:"minecraft:{job}",level:{level},type:"minecraft:{biome}"}}}}', times))
    context.case("wandering trader", lambda: sample(f'summon wandering_trader 0.5 {FLOOR} 0.5 {{NoAI:1b,Silent:1b,Tags:["seller"]}}', 400))
