# SPDX-License-Identifier: AGPL-3.0-only
"""Keep the framed TCP response and four raw UDP replies per phase in hex. UDP order is
basic, full, full, basic on one challenge. A missing repeat alone suggests challenge
lifetime or rate limiting. Compare the player count with names independently. Eight reads
on seed zero expose shuffled order. An absent icon despite a file tests PNG publication.
"""
from probekit import listing
from probekit.views import wire


def prepare(context):
    server = context.server
    server.world = server.directory / "NamedPlain"
    server.settings["properties"].update({"level-name": "NamedPlain", "enable-query": True, "query.port": server.port})


def run(context):
    server = context.server

    def join():
        return [server.join(name) for name in ("alice", "bob", "cara")]

    def read():
        return {"status": [listing.status(server) for _ in range(8)], "query": listing.query(server)}

    players = join()
    context.case("without icon", read)
    server.stop()
    ((server.directory if server.kind == "official" else server.world) / "server-icon.png").write_bytes(listing.icon())
    server.start()
    players = join()
    context.case("with icon", read)
    for consent in (False, True):
        wire(players[1], "client_information", b"\x05en_us" + bytes([2, 0, 1, 127, 1, 0, consent, 0]))
        players[1].rows()
        # Observe both sides of a possibly cached server-list response.
        context.case(f"consent {consent} immediate", read)
        server._reach(server.game_time() + 120, 15)
        context.case(f"consent {consent} after six seconds", read)
    server.stop()
    server.settings["properties"]["hide-online-players"] = True
    server.start()
    join()
    context.case("hidden", read)
