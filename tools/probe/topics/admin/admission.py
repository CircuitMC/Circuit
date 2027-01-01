# SPDX-License-Identifier: AGPL-3.0-only
"""A refusal before the held acknowledgement is a login decision. A refusal only after
release shows a second admission check. Compare list with both clients' final packets.
Eight fresh pairs on seed zero alternate release order to distinguish a reserved slot
from first-to-finish. A client rejected before reaching the gate cannot demonstrate a race.
"""
from probekit import ProbeError

KEEP = {"login", "disconnect", "kick_disconnect", "success", "finish_configuration", "player_info", "player_remove"}


def run(context):
    server = context.server

    def console(line):
        # Joining the toolkit's extra operator would occupy the only slot.
        if server.kind == "official":
            return server.ask(line)
        begin = len(server.lines)
        server.raw("tick query" if line == "list" else line, "seed")
        end = server.wait(r"^Seed: ", begin, 10)
        return server.lines[begin:end]

    def join(name, hold=False):
        client = server.join(name, want=KEEP, timed=True, hold=hold, refusal=True, timeout=35)
        if hold and not client.held and client.entity is not None:
            raise ProbeError("client did not stop at configuration")
        return client

    def finish(*pair):
        for client in pair:
            client.release()
        joined = [client.admitted() for client in pair]
        server._reach(server.game_time() + 5, 10)
        return {"admitted": joined, "players": console("list"), "packets": [client.timeline(KEEP) for client in pair]}

    def attempt(first, second=None, reverse=False, change=None):
        pair = []
        try:
            pair.append(join(first, hold=bool(change) or first != second))
            if second:
                pair.append(join(second, hold=first != second))
            if reverse:
                pair.reverse()
            before = [client.held for client in pair]
            replies = console(change) if change else []
            return {"order": [p.name for p in pair], "held": before, "change": replies, **finish(*pair)}
        finally:
            for client in pair:
                client.quit()
            server._reach(server.game_time() + 3, 10)

    context.case("replace", lambda: attempt("same", "same"))
    for i in range(8):
        context.case(f"race {i}", lambda: attempt(f"first{i}", f"second{i}", i % 2))
    context.case("enable whitelist", lambda: attempt("guest", change="whitelist on"))
    console("whitelist off")
    # Prime the offline profile cache before trying to ban a player between phases.
    join("returning").quit()
    server._reach(server.game_time() + 5, 10)
    context.case("ban", lambda: attempt("returning", change="ban returning"))
