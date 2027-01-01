# SPDX-License-Identifier: AGPL-3.0-only
"""Compare abilities on entry with saved flying and mayfly flags for both ways into flight.
A different value only after restart suggests persistence. For same-name logins compare
both connections with a witness. Roster removal, add and disconnect order distinguish
replacement from refusal. Four trials per phase on seed zero alternate release order.
Compare the three timelines on one millisecond clock to reject missed races.
"""
from probekit import ProbeError
from probekit.views import BODY, CHAT, View, check, wire

ROSTER = CHAT | BODY | {"player_info", "player_remove", "player_info_remove", "login", "abilities",
                        "player_abilities", "respawn", "position", "kick_disconnect", "disconnect", "game_state_change",
                        "success", "login_start", "client_command"}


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
    witness = server.join("watch", want=["player_info"], timed=True)
    for name in ("direct", "spectator"):
        context.case(name + " after restart", lambda: return_flight(name))

    def overlap(phase, index):
        name = phase + str(index)
        old = server.join(name, want=["player_info"], timed=True)
        start = len(witness.timeline(ROSTER))
        server.setup(f"tp {name} 0.5 -60 0.5")
        server.step(4)
        if phase == "respawning":
            server.setup(f"kill {name}")
            server.step(2)
        elif phase == "travel":
            server.setup(f"gamemode creative {name}")
        new = server.join(name, want=["player_info"], timed=True, hold="login", refusal=True, timeout=20)
        if not new.held:
            raise ProbeError("second client missed the login gate")
        if index % 2:
            new.release()
        if phase == "respawning":
            try:
                old.send("client_command", actionId="perform_respawn")
            except ProbeError:
                if not any(way == "status" and packet == "end" for _, way, packet, _ in old.timeline(ROSTER)):
                    raise
        elif phase == "travel":
            server.ask(f"execute in the_nether run tp {name} 0.5 150 0.5")
        if not index % 2:
            new.release()
        admitted = new.admitted()
        server.step(4)
        witness.rows()
        result = {"admitted": admitted, "first": old.timeline(ROSTER), "second": new.timeline(ROSTER),
                  "watch": witness.timeline(ROSTER)[start:],
                  **check(server, "list", f"data get entity {name} Dimension", f"data get entity {name} Pos")}
        new.quit()
        old.quit()
        return result

    for phase in ("still", "respawning", "travel"):
        for i in range(4):
            context.case(f"{phase} {i}", lambda: overlap(phase, i))
