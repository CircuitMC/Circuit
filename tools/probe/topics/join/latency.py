# SPDX-License-Identifier: AGPL-3.0-only
"""Clock values in each stream are milliseconds from the common start. Use the login
row as its origin. Compare transmitted ids with the returned ones, then each roster update
with the two imposed delays. A kick at the first reply differs from a timeout measured from
the outstanding request. Repeat before pack selection. A disconnect with no heartbeat
sent there points to a separate configuration deadline. Survival is bounded by the trial.
"""
from probekit import ProbeError

KEEP = {"login", "player_info", "player_remove", "player_info_remove", "keep_alive", "disconnect", "kick_disconnect"}
DELAYS = (("near", "normal", 25), ("far", "normal", 650), ("late", "normal", 18000),
          ("twice", "duplicate", 0), ("wrong", "wrong", 0), ("silent", "missing", 0))


def run(context):
    server = context.server
    players = {}
    for name, mode, delay in DELAYS:
        players[name] = server.join(name, timed=True, want=KEEP, heartbeat={"delay": delay, "mode": mode})
    server._reach(server.game_time() + 2440, 220)

    def history(client):
        rows = client.timeline(KEEP)
        if not any(packet == "keep_alive" and way == "rx" for _, way, packet, _ in rows):
            raise ProbeError("no play keep-alive received")
        return rows

    for name, client in players.items():
        context.case(name, lambda: history(client))
    context.case("still online", lambda: server.ask("list"))
    for client in players.values():
        client.quit()

    def pending(client):
        rows = client.timeline(KEEP | {"select_known_packs", "known_packs", "success", "finish_configuration"})
        if not any(way == "status" and packet == "waiting" for _, way, packet, _ in rows):
            raise ProbeError("client did not wait for pack selection")
        return rows

    for name, mode, delay in DELAYS:
        players[name] = server.join("cfg_" + name, timed=True, want=KEEP, defer_selection=True,
                                    heartbeat={"delay": delay, "mode": mode})
    server._reach(server.game_time() + 1100, 90)
    for name, client in players.items():
        context.case("configuration " + name, lambda: pending(client))
