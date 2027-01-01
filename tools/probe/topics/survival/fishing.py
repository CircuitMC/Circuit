# SPDX-License-Identifier: AGPL-3.0-only
"""Repeated open water casts and a fresh cast per interruption. Seed, count and cutoff in JSON.

Use particle positions, sound, bobber metadata and Motion to date approach, bite
and release. Compare across casts before treating a delay as fixed. Record the
failure to bite by the cutoff too. Removal before the column leaves points to a
distance or owner test. A surviving line after the return or restart needs the
original owner link. Check the rod and the watcher independently of the bobber.
"""
from probekit import ProbeError
from probekit.survival import Trial, move, passed, restart

HOOK = {"fishing_bobber": ("UUID", "Pos", "Motion", "Rotation", "Owner", "OnGround")}
EXTRA = ("world_particles", "particle", "rel_entity_move", "entity_move_look", "sync_entity_position")


def run(context):
    server, settings = context.server, context.data["defaults"]
    trial = Trial(context, "alice", "watch", rate=200)
    server.setup("gamerule spawnChunkRadius 0", "fill -9 -60 2 9 -58 25 water",
                 "fill -10 -60 -1 10 -58 1 stone", "fill -10 -60 26 10 -58 26 stone",
                 "fill -10 -60 2 -10 -58 25 stone", "fill 10 -60 2 10 -58 25 stone")

    def cast():
        server.setup("?setblock 0 -57 0 air", "?clear alice", "tp alice 0.5 -57 0.5 0 20",
                     "tp watch 4.5 -55 8.5")
        server.step(5)
        server.setup("item replace entity alice weapon.mainhand with fishing_rod")
        server.step(3)
        trial.events()
        alice = trial.players["alice"]
        alice.use(0, 20)
        alice.request(op="settle")
        if not passed(server.ask("execute if entity @e[type=fishing_bobber]")):
            raise ProbeError("cast did not create a bobber")

    def follow(ticks):
        rows = []
        for t in range(ticks):
            server.step()
            rows.append(trial.snapshot(HOOK, mark=t))
        return trial.timeline(rows, "watch", extra=EXTRA)

    def bite():
        cast()
        result = follow(settings["ticks"])
        alice = trial.players["alice"]
        if passed(server.ask("execute if entity @e[type=fishing_bobber]")):
            alice.use(0, 20)
        server.step(6)
        return {**result, "rod": trial.data("alice", ("Inventory",)), "events": trial.events("alice", extra=EXTRA)}

    for i in range(settings["casts"]):
        context.case(f"open water {i + 1}", bite)

    def interrupt(how):
        cast()
        result = {"before": follow(20)}
        if how == "portal":
            server.setup("setblock 0 -57 0 end_portal")
            trial.players["alice"].batch(move(.5, -57, .5, True))
            result["after"] = follow(12)
            result["dimension"] = trial.data("alice", ("Dimension",))
            result["away"] = trial.snapshot(HOOK, "the_end")
            server.setup("execute in minecraft:overworld run tp alice 0.5 -57 1.5")
            if context.version.can("player_loaded_packet"):
                trial.players["alice"].send("player_loaded")
        elif how == "unload":
            server.setup("tp alice 400.5 -60 400.5")
            result["owner left"] = follow(4)
            server.setup("forceload remove all", "tp watch 405.5 -60 400.5")
            for client in trial.players.values():
                client.look(0, 0)
            result["loaded"] = []
            for _ in range(30):
                server.step(20)
                loaded = [passed(server.ask(f"execute if loaded 0 -58 {z}")) for z in (8, 20)]
                result["loaded"].append(loaded)
                if not any(loaded):
                    break
            server.load(-16, -16, 31, 31)
            server.setup("tp watch 4.5 -55 8.5", "tp alice 0.5 -57 0.5")
        else:
            restart(server)
            trial.players = {name: server.join(name) for name in ("watch", "alice")}
            server.setup("tick rate 100")
        result["returned"] = follow(12)
        return {**result, "rod": trial.data("alice", ("Inventory",)), "events": trial.events("alice", extra=EXTRA)}

    for interruption in ("portal", "unload", "restart"):
        context.case(interruption, lambda: interrupt(interruption))
