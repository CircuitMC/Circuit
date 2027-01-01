# SPDX-License-Identifier: AGPL-3.0-only
"""Compare abilities on entry with saved flying and mayfly flags for both ways into flight.
A different value only after restart suggests persistence. For same-name logins compare
both connections with a witness. Roster removal, add and disconnect order distinguish
replacement from refusal. Use the actual times relative to each login to reject missed races.
"""
from probekit.scene import BODY, CHAT, View, check, wire

ROSTER = CHAT | BODY | {"player_info", "player_remove", "player_info_remove", "login", "abilities",
                        "player_abilities", "respawn", "position", "kick_disconnect", "disconnect", "game_state_change"}


def run(context):
    server, view = context.server, View(context)
    server.setup("tick rate 50")

    def flight(name, from_spectator):
        player = server.join(name)
        server.setup(f"gamemode {'spectator' if from_spectator else 'creative'} {name}", f"tp {name} 0.5 -50 0.5")
        server.step(3)
        if from_spectator:
            server.setup(f"gamemode creative {name}")
        else:
            wire(player, "player_abilities", bytes([2]))
        result = [view.read(player, ROSTER), server.ask(f"data get entity {name} abilities")]
        player.quit()
        server.step(4)
        return [*result, return_flight(name)]

    def return_flight(name):
        player = server.join(name)
        server.step(3)
        result = [view.read(player, ROSTER), check(server, f"data get entity {name} abilities", f"data get entity {name} Pos")]
        player.quit()
        return result

    for name in ("direct", "spectator"):
        context.case(name, lambda: flight(name, name == "spectator"))
    server.stop()
    server.start()
    server.freeze()
    server.setup("tick rate 50")
    witness = server.join("watch", want=["player_info"])
    for name in ("direct", "spectator"):
        context.case(name + " after restart", lambda: return_flight(name))

    def overlap(name):
        old = server.join(name, want=["player_info"], timed=True)
        server.setup(f"tp {name} 0.5 -60 0.5")
        server.step(4)
        witness.rows()
        if name == "respawning":
            server.setup("kill respawning")
            server.step(2)
            old.send("client_command", actionId="perform_respawn")
        elif name == "travel":
            server.setup("gamemode creative travel", "execute in the_nether run tp travel 0.5 150 0.5")
        new = server.join(name, want=["player_info"], timed=True, refusal=True, timeout=40)
        server.step(4)
        result = {"first": old.timeline(ROSTER), "second": new.timeline(ROSTER), "watch": view.read(witness, ROSTER),
                  **check(server, "list", f"data get entity {name} Dimension", f"data get entity {name} Pos")}
        new.quit()
        old.quit()
        return result

    for name in ("still", "respawning", "travel"):
        context.case(name, lambda: overlap(name))
