# SPDX-License-Identifier: AGPL-3.0-only
"""Repeated per weapon, shield setting and interruption on the seed in the definition.

Compare original charges, hand wear and spawned types in order. No discharge, an
ordinary replacement arrow and a fired star mean three different AI paths. Relate
shield wear and health to contact and to the burst separately. The boost control
distinguishes an attached rocket from free flight by metadata and its position.
After departure check both dimensions, owner damage, remaining fuse and glide on
return. Count an interruption only if the rocket was still alive at the boundary.
"""
from probekit.survival import Trial, action, dig, move, respawn

STAR = "{flight_duration:1,explosions:[{shape:burst,colors:[I;16711680]}]}"
ROCKET = '{id:"minecraft:firework_rocket",count:1,components:{"minecraft:fireworks":' + STAR + "}}"
ROCKETS = {"firework_rocket": ("UUID", "Pos", "Motion", "Life", "LifeTime", "Owner", "FireworksItem", "ShotAtAngle")}
BODY = ("Inventory", "Health", "Pos", "Motion", "FallFlying", "Dimension")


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
        server.setup(f"summon {kind} 0.5 -60 9.5 {{PersistenceRequired:1b,IsImmuneToZombification:1b}}",
                     f"item replace entity @e[type={kind},limit=1] weapon.mainhand with crossbow[charged_projectiles=[{charges}]]")
        groups = {kind: ("Pos", "Health", "HandItems", "equipment"), **ROCKETS,
                  "arrow": ("Pos", "Motion", "inGround"), "spectral_arrow": ("Pos", "Motion", "inGround")}
        rows, last = [], None
        for tick in range(settings["wait"]):
            row = trial.snapshot(groups, mark=tick)
            rows.append(row)
            if row["firework_rocket"] or row["arrow"] or row["spectral_arrow"]:
                if last is None:
                    last = tick
            if last is not None and tick >= last + 36:
                break
            server.step()
        result = {"first projectile": last, **trial.timeline(rows), "target": trial.data("alice", BODY)}
        alice.batch(dig())
        if result["target"]["Health"] <= 0:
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
        before = trial.data("alice", BODY)
        alice.use(0, 0)
        alice.request(op="settle")
        rows = []
        for tick in range(42):
            if tick == 3:
                if how == "logout":
                    alice.quit()
                if how == "death":
                    server.setup("kill alice")
                if how == "nether":
                    server.setup("execute in minecraft:the_nether run tp alice 0.5 120 0.5")
            row = trial.snapshot(ROCKETS, mark=tick)
            if how == "nether" and tick >= 3:
                row["nether"] = trial.snapshot(ROCKETS, "the_nether")
            if tick < 3 or how in ("nether", "control"):
                row["player"] = trial.data("alice", BODY)
            rows.append(row)
            server.step()
        result = {"before": before, **trial.timeline(rows, "watch")}
        if how == "logout":
            trial.players["alice"] = server.join("alice")
        elif how == "death":
            respawn(alice)
        elif how == "nether":
            server.setup("execute in minecraft:overworld run tp alice 0.5 -30 0.5")
        server.step(4)
        return {**result, "after": trial.data("alice", BODY), "events": trial.events()}

    for mode in ("control", "logout", "death", "nether"):
        context.case(f"boost {mode}", lambda: [boost(mode) for _ in range(settings["copies"])])
    for kind in ("pillager", "piglin"):
        for mixed in (False, True):
            for raised in (True, False):
                context.case(f"{kind} mixed {mixed} raised {raised}",
                             lambda: [discharge(kind, mixed, raised) for _ in range(settings["copies"])])
