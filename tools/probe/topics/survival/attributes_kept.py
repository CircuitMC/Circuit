# SPDX-License-Identifier: AGPL-3.0-only
"""One player per trip, so that an earlier trip leaves nothing behind. All of it is deterministic.

Before a trip the player gets two bases, modifiers of every operation, one of them on an
attribute without a base of its own, an effect and a health above 20. "saved" is the list
in the player's data, "read" the answers of the command, "sent" the attribute and health
packets in order. Compare "before" with "after": a base that returns to its default was
dropped with the old body. The control changes nothing but the gear.
"""
from probekit.survival import Trial, move, restart, respawn, value

END = "execute in minecraft:the_end run"
KEYS = ("max_health", "movement_speed", "luck", "scale", "armor", "attack_damage", "step_height", "gravity")
EXTRA = ("entity_update_attributes",)


def run(context):
    server = context.server
    trial = Trial(context, "alice", "watch", rate=40)
    server.setup("gamerule naturalRegeneration false", "gamerule doImmediateRespawn false")

    def state(name):
        found = server.ask(f"data get entity {name} attributes")
        return {"saved": value(found, optional=True), "read": {key: server.ask(f"attribute {name} {key} get") for key in KEYS},
                **trial.data(name, ("Health", "AbsorptionAmount", "active_effects"), ("active_effects",))}

    def sent(name):
        return [e for e in trial.events(name, extra=EXTRA)[name] if e[0] in (*EXTRA, "update_health", "respawn")]

    def prepared(name, gear=False):
        if name not in trial.players:
            trial.players[name] = server.join(name)
        server.setup(f"tp {name} 0.5 -60 0.5", f"?clear {name}")
        server.step(5)
        if gear:
            server.setup(f"item replace entity {name} armor.chest with iron_chestplate")
        else:
            server.setup(f"attribute {name} max_health base set 30", f"attribute {name} scale base set 1.5",
                         f"attribute {name} max_health modifier add ev:x 4 add_value",
                         f"attribute {name} luck modifier add ev:x 2 add_value",
                         f"attribute {name} luck modifier add ev:y 0.5 add_multiplied_base",
                         f"attribute {name} luck modifier add ev:z 0.5 add_multiplied_total",
                         f"attribute {name} step_height modifier add minecraft:sprinting 1 add_value",
                         f"effect give {name} speed 600 1")
        server.step(3)
        server.setup(f"effect give {name} instant_health 1 9")
        server.step(3)
        return {"setting": sent(name), "before": state(name)}

    def die(name, keep, gear=False):
        server.setup(f"gamerule keepInventory {str(keep).lower()}")
        row = prepared(name, gear)
        server.setup(f"kill {name}")
        server.step(2)
        row["dying"] = sent(name)
        respawn(trial.players[name])
        server.step(3)
        return {**row, "sent": sent(name), "after": state(name)}

    context.case("death", lambda: die("dora", False))
    context.case("death keeping the inventory", lambda: die("kim", True))
    context.case("death with armor alone", lambda: die("gil", True, True))

    def rejoin(name, how):
        row = prepared(name)
        if how == "restart":
            restart(server)
            trial.players.clear()
        else:
            trial.players[name].quit()
            server.step(3)
        trial.players[name] = server.join(name)
        server.step(5)
        return {**row, "sent": sent(name), "after": state(name)}

    context.case("rejoin", lambda: rejoin("rei", "rejoin"))

    def travel(name, level):
        row = prepared(name)
        server.setup(f"execute in minecraft:{level} run tp {name} 0.5 120 0.5")
        trial.players[name].rows()
        if context.version.can("player_loaded_packet"):
            trial.players[name].send("player_loaded")
        server.step(5)
        return {**row, "sent": sent(name), "after": state(name)}

    context.case("command to the nether", lambda: travel("nell", "the_nether"))

    def home(name):
        row = prepared(name)
        server.setup(f"{END} forceload add 96 0", f"{END} fill 98 79 -2 102 79 2 obsidian",
                     f"{END} fill 98 80 -2 102 83 2 air", f"{END} tp {name} 101.5 80 0.5")
        client = trial.players[name]
        client.rows()
        if context.version.can("player_loaded_packet"):
            client.send("player_loaded")
        server.step(5)
        row["in the end"] = state(name)
        sent(name)
        server.setup(f"{END} setblock 100 80 0 end_portal")
        client.batch(move(100.5, 80.2, .5))
        server.step(3)
        client.send("client_command", actionId="perform_respawn")
        client.rows()
        if context.version.can("player_loaded_packet"):
            client.send("player_loaded")
        server.step(5)
        return {**row, "dimension": trial.data(name, ("Dimension",)), "sent": sent(name), "after": state(name)}

    context.case("return from the end", lambda: home("enid"))
    context.case("restart", lambda: rejoin("sam", "restart"))
