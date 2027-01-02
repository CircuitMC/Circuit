# SPDX-License-Identifier: AGPL-3.0-only
"""Repeated per weapon, shield setting and interruption on the seed in the definition.

Compare original charges, hand wear and spawned types in order. No discharge, an
ordinary replacement arrow and a fired star mean three different AI paths. Relate
shield wear and health to contact and to the burst separately. The boost control
distinguishes an attached rocket from free flight by metadata and its position.
After departure check both dimensions, owner damage, remaining fuse and glide on
return. Count an interruption only if the rocket was still alive at the boundary.
"""
from probekit.film import Film
from probekit.survival import Trial, action, dig, move, respawn

STAR = "{flight_duration:1,explosions:[{shape:burst,colors:[I;16711680]}]}"
ROCKET = '{id:"minecraft:firework_rocket",count:1,components:{"minecraft:fireworks":' + STAR + "}}"
ROCKETS = {"firework_rocket": ("UUID", "Pos", "Motion", "Life", "LifeTime", "Owner", "FireworksItem", "ShotAtAngle")}
BODY = "Inventory equipment Health Pos Motion FallFlying Dimension"
KEPT = {**ROCKETS, **dict.fromkeys(("pillager", "piglin"), ("Pos", "Health", "HandItems", "equipment")),
        **dict.fromkeys(("arrow", "spectral_arrow"), ("Pos", "Motion", "inGround"))}


def prepare(context):
    context.film = Film(context.server, *(f"@e[type={kind}]" for kind in KEPT), players={"alice": BODY})


def read(rows):
    found = {}
    for row in rows:
        kind = row["id"]
        found.setdefault(kind, []).append({key: row[key] for key in KEPT[kind] if key in row})
    return found


def run(context):
    server, settings = context.server, context.data["defaults"]
    trial = Trial(context, "alice", "watch", rate=200)
    server.setup("gamerule naturalRegeneration false", "time set midnight",
                 "execute in minecraft:the_nether run forceload add 0 0", "spawnpoint alice 0 -60 0",
                 "fill -3 -60 -2 3 -56 -2 obsidian", "fill -1 -60 8 1 -60 10 glass", "setblock 0 -60 9 air")

    def reset():
        server.setup("gamemode creative alice", "?kill @e[type=!player]", "?clear alice",
                     "?effect clear alice", "effect give alice instant_health 1 9")
        server.step(65)
        server.setup("?kill @e[type=item]", "gamemode survival alice")

    def discharge(kind, mixed, shield):
        reset()
        charges = ROCKET + (",{id:arrow},{id:spectral_arrow}" if mixed else "")
        server.setup("tp alice 0.5 -60 0.5 0 0", "tp watch 4.5 -57 5.5",
                     "item replace entity alice weapon.offhand with shield", "effect give alice health_boost 60 9",
                     "effect give alice instant_health 1 9")
        server.step(22)
        alice = trial.players["alice"]
        trial.events()
        if shield:
            alice.use(0, 0, hand=1)
            server.step(8)
        server.setup(f"summon {kind} 0.5 -60 9.5 {{PersistenceRequired:1b,IsImmuneToZombification:1b}}")
        server.step(1)   # Circuit finds a body one tick after it was summoned
        server.setup(f"item replace entity @e[type={kind},limit=1] weapon.mainhand with crossbow[charged_projectiles=[{charges}]]")
        result = context.film.follow(min(settings["wait"], 190), lambda t: trial.events("alice"), read)
        alice.batch(dig())
        if result[-1][1]["alice"]["Health"] <= 0:
            respawn(alice)
        return result

    def boost(how):
        reset()
        alice = trial.players["alice"]
        server.setup("tp watch 4.5 -31 2.5", "tp alice 0.5 -30 0.5 0 0",
                     "item replace entity alice armor.chest with elytra",
                     f"item replace entity alice weapon.mainhand with firework_rocket[fireworks={STAR}]")
        server.step(3)
        trial.events()
        alice.batch(move(.5, -30.1, .5), action(alice, "start_fall_flying"))
        alice.request(op="settle")

        def act(t):
            if t == 0:
                alice.use(0, 0)
                alice.request(op="settle")
            if t == 3:
                if how == "logout":
                    alice.quit()
                if how == "death":
                    server.setup("kill alice")
                if how == "nether":
                    server.setup("execute in minecraft:the_nether run tp alice 0.5 120 0.5")
            return trial.events("watch")
        result = {"flight": context.film.follow(42, act, read)}
        if how == "logout":
            trial.players["alice"] = server.join("alice")
        elif how == "death":
            respawn(alice)
        elif how == "nether":
            server.setup("execute in minecraft:overworld run tp alice 0.5 -30 0.5")
        server.step(4)
        return {**result, "after": context.film.follow(0, read=read)[0][1], "events": trial.events()}

    for mode in ("control", "logout", "death", "nether"):
        context.case(f"boost {mode}", lambda: [boost(mode) for _ in range(settings["copies"])])
    for kind in ("pillager", "piglin"):
        for mixed in (False, True):
            for raised in (True, False):
                context.case(f"{kind} mixed {mixed} raised {raised}",
                             lambda: [discharge(kind, mixed, raised) for _ in range(settings["copies"])])
