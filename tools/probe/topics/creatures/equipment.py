# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718, eight waves at each difficulty, fixed day 64 midnight in previously uninhabited areas.
First sightings give natural gear, enchants, flags and explicit drop chances (missing means omitted).
Compare wells by slot, pickup flag and griefing. A changed slot with guaranteed drop chance implicates
pickup, gear only after credited deaths implicates loot. Forced pickup controls occupy the last two
wells. Empty wells and Peaceful are counts too. Compare the same birth turn across waves to match
inhabited time. Birth turn zero exposes an already populated area.
"""
from probekit import field


def prepare(context):
    field.prepare(context, ("Pos", "UUID", "IsBaby", "CanPickUpLoot", "PersistenceRequired", "Item", *field.GEAR),
                  selectors=("@e[type=zombie,tag=!seen]", "@e[type=skeleton,tag=!seen]", "@e[type=item,tag=!seen]"),
                  kinds=("zombie", "skeleton", "item"), extra=("tag @s add seen",))


def run(context):
    s = context.server
    alice = s.join("alice")
    s.setup("tick rate 500", "time set 1554000", "?gamemode survival alice", "effect give alice resistance infinite 4 true")

    def wave(level, number, centre):
        grief = bool(number % 2)
        s.rules(mob_spawning=False, mob_griefing=grief)
        field.clear(s)
        s.setup(f"?difficulty {level}", "forceload remove all")
        s.load(centre - 16, -16, centre + 31, 31)
        # A raised glass box with a separate cell per mob. Loose gear cannot merge across wells.
        cells = [(centre + x + .5, z + .5) for x in range(5, 21, 2) for z in range(1, 9, 2)]
        s.setup(f"fill {centre-1} -61 -1 {centre+1} -57 1 glass hollow",
                f"fill {centre+4} -51 0 {centre+20} -47 8 glass",
                *(f"fill {int(x)} -50 {int(z)} {int(x)} -48 {int(z)} air" for x, z in cells),
                f"tp alice {centre+.5} -60 0.5")
        alice.look(0, 0)
        s.step(10)
        start = s.game_time()
        s.rules(mob_spawning=True)
        first = field.measure(context, 180)
        s.rules(mob_spawning=False)
        if level == "peaceful":
            return {"centre": centre, "first": first}
        commands = ["?kill @e[type=item]"]
        for i, (x, z) in enumerate(cells):
            kind = ("zombie", "skeleton")[i % 2]
            if i >= len(cells) - 2:
                commands.append(f'summon {kind} {x} -50 {z} {{CanPickUpLoot:1b,Tags:["control","well{i}","test"]}}')
            else:
                commands += [f"?tag @e[type={kind},tag=!test,limit=1] add well{i}",
                             f"?tag @e[tag=well{i}] add test", f"?tp @e[tag=well{i}] {x} -50 {z}"]
            if (i // 2 + number // 2) % 2:
                commands.append(f"?tag @e[tag=well{i}] add credit")
            for item in ("diamond_helmet", "diamond_sword"):
                commands.append(f'execute if entity @e[tag=well{i}] run summon item {x} -50 {z} '
                                f'{{Item:{{id:"minecraft:{item}",count:1}},PickupDelay:0s,Tags:["offer"]}}')
        s.setup(*commands, "?tag @e[tag=test] remove seen")
        before = field.measure(context, 30)
        s.setup("?tag @e[tag=test] remove seen", "?tag @e[tag=offer] remove seen")
        after = field.measure(context, 1)
        s.setup("?kill @e[tag=offer]", "?execute as @e[tag=test,tag=credit] run damage @s 1000 player_attack by alice",
                "?execute as @e[tag=test,tag=!credit] run damage @s 1000 generic_kill")
        drops = field.measure(context, 1)
        # Preserve identity across stages without comparing newly generated UUIDs.
        ids = {}
        for part in (first, before, after, drops):
            for row in part["rows"]:
                row["id"] = ids.setdefault(tuple(row.pop("UUID")), len(ids))
        return {"centre": centre, "start": start, "grief": grief, "first": first, "offers": before, "after": after, "drops": drops}

    for i, level in enumerate(("peaceful", "easy", "normal", "hard")):
        for number in range(8):
            context.case(f"{level} wave {number}", lambda: wave(level, number, 1024 + (8 * i + number) * 512))
