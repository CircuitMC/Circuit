# SPDX-License-Identifier: AGPL-3.0-only
"""Every projectile against every kind of target.

One target and one projectile per spot, 14 blocks apart. The target stands on stone; the projectile starts 2.5 blocks west
of it just above half its height and flies east at one block per tick, so it arrives in the third tick. Compare the target's
health, fire, motion and effects, and whether the projectile is still there: gone, stuck, turned back or passed.
A target listed as null no longer exists. Seed 1729, one copy each; what a potion or a shulker bullet does depends only
on the fields given here.
"""
from probekit.film import Film

SHOTS = {
    "arrow": "", "spectral_arrow": "", "trident": "", "snowball": "", "egg": "", "ender_pearl": "", "experience_bottle": "",
    "potion": "Item:{id:splash_potion,count:1,components:{potion_contents:{potion:poison}}}",
    "small_fireball": "acceleration_power:0d", "fireball": "acceleration_power:0d,ExplosionPower:0b",
    "wither_skull": "acceleration_power:0d", "dragon_fireball": "acceleration_power:0d", "shulker_bullet": "Steps:0", "llama_spit": "",
    "wind_charge": "acceleration_power:0d", "breeze_wind_charge": "acceleration_power:0d",
    "firework_rocket": "ShotAtAngle:1b,LifeTime:40,FireworksItem:{id:firework_rocket,count:1,components:{fireworks:{explosions:[{shape:star,colors:[I;255]}]}}}"}
STILL = "NoAI:1b"
TARGETS = {**{kind: (height, STILL) for kind, height in {
    "cow": 1.4, "zombie": 1.95, "skeleton": 1.99, "spider": .9, "enderman": 2.9, "blaze": 1.8, "witch": 1.95, "breeze": 1.77, "shulker": 1.0,
    "iron_golem": 2.7, "snow_golem": 1.9, "villager": 1.95, "creeper": 1.7, "ghast": 4.0, "wither_skeleton": 2.4, "phantom": .5, "magma_cube": .52,
    "turtle": .4, "armadillo": .65, "allay": .6, "bee": .6, "chicken": .7, "horse": 1.6, "zombified_piglin": 1.95, "drowned": 1.95}.items()},
    "creaking": (2.7, STILL), "wither": (3.5, "NoAI:1b,Invul:0"), "ender_dragon": (8.0, "NoAI:1b"),
    "armor_stand": (1.975, ""), "oak_boat": (.5625, ""), "minecart": (.7, ""),
    "chest_minecart": (.7, ""), "tnt_minecart": (.7, ""), "furnace_minecart": (.7, ""),
    "tnt": (.98, "fuse:200"), "falling_block": (.98, "BlockState:{Name:sand}"),
    "item": (.25, "Item:{id:stone,count:1}"), "experience_orb": (.5, "Value:3"),
    "end_crystal": (2.0, ""), "interaction": (1.0, "width:1f,height:1f"), "item_display": (1.0, "item:{id:stone,count:1}"),
    "fireball": (1.0, "acceleration_power:0d,ExplosionPower:0b"), "wind_charge": (.3125, "acceleration_power:0d"), "shulker_bullet": (.3125, "Steps:0"),
    "arrow": (.5, ""), "marker": (.5, "")}
Y = -40
KEYS = "id Pos Motion Health HurtTime DeathTime Fire active_effects HasVisualFire fuse inGround Invul wasOnFire".split()


def prepare(context):
    context.film = Film(context.server, *(f"@e[type=!player,x=-500,y=-60,z={z},dx=1000,dy=200,dz=13]" for z in range(1, 99, 14)))


def run(context):
    s = context.server
    s.setup("tick rate 200")
    kinds = set(context.reports.names("entity_type").values())
    potion = "splash_potion" if "splash_potion" in kinds else "potion"

    def census(rows):
        found = {}
        for row in rows:
            x, z = row["Pos"][0], row["Pos"][2]
            name = (row.get("Tags") or ["new"])[0]
            found.setdefault(round((z - 8.5) / 14) * 7 + int((x + 3) // 14), []).append([name, {k: row[k] for k in KEYS if k in row}])
        return found

    def volley(shot, more):
        for _ in range(2):
            s.setup("?kill @e[type=!player]")
            s.step(21)
        names = list(TARGETS)
        kind = potion if shot == "potion" else shot
        if kind not in kinds:
            return None
        s.setup(*(f"fill {14 * i - 3} {Y - 1} 5 {14 * i + 9} {Y - 1} 95 stone" for i in range(7)))
        s.step(1)
        commands = []
        for i, name in enumerate(names):
            x, z = 14 * (i % 7), 14 * (i // 7) + 8
            height, data = TARGETS[name]
            commands += [f"?summon {name} {x}.5 {Y} {z}.5 {{Tags:[target]{',' + data if data else ''}}}",
                    f"?summon {kind} {x - 2}.0 {Y + height / 2 + .05:.3f} {z}.5 {{Tags:[shot],Motion:[1d,0d,0d]{',' + more if more else ''}}}"]
        result = {}
        for t, rows in context.film.record(12, census, commands, keep=(2, 3, 4, 6, 12)):
            for i, name in enumerate(names):
                result.setdefault(name, {})[t] = rows.get(i, [])
        return result

    for shot, more in SHOTS.items():
        context.case(shot, lambda: volley(shot, more))
