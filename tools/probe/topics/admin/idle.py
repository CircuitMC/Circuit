# SPDX-License-Identifier: AGPL-3.0-only
"""One-minute timeout. Read the packet files passively so that a tab completion does not
itself count as activity. Compare login, action and disconnect times in milliseconds from
each client's start. A delay of about thirty seconds relative to the control indicates that
the action renewed the timeout. The frozen trial separates wall time from world time.
"""
from probekit.scene import BODY, CHAT

KEEP = CHAT | BODY | {"login", "player_info", "player_remove", "player_info_remove", "keep_alive", "position",
                     "respawn", "client_command", "window_click", "look", "held_item_slot", "disconnect", "kick_disconnect"}


def run(context):
    server = context.server

    def participants(names):
        return {name: server.join(name, want=KEEP, timed=True, heartbeat={"delay": 0, "mode": "normal"}) for name in names}

    def observe(players):
        return {name: client.timeline(KEEP) for name, client in players.items()}

    server.setup("setidletimeout 1")
    players = participants(("idle", "turn", "slot", "click", "travel", "again"))
    server.setup("gamemode creative travel")
    server._reach(server.game_time() + 540, 60)
    players["turn"].look(90, 0)
    players["slot"].send("held_item_slot", slotId=2)
    players["click"].click(0, 9)
    server.setup("execute in the_nether run tp travel 0.5 150 0.5", "kill again")
    players["again"].send("client_command", actionId="perform_respawn")
    server._reach(server.game_time() + 1400, 120)
    context.case("running", lambda: observe(players))
    for client in players.values():
        client.quit()
    server.freeze()
    frozen = participants(("frozen",))
    context.case("frozen", lambda: freeze(frozen["frozen"]))
    server.setup("tick unfreeze", "setidletimeout 0")


def freeze(client):
    import subprocess
    try:
        client.process.wait(timeout=68)
    except subprocess.TimeoutExpired:
        pass
    return client.timeline(KEEP)
