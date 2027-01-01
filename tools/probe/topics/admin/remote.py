# SPDX-License-Identifier: AGPL-3.0-only
"""Only the test server's ephemeral RCON service is used. Record positive and negative
login controls without saving credentials. Compare the ends of a multiline Unicode result
and its byte count to distinguish truncation from segmentation. A reply to stop before the
disconnect determines what an orderly shutdown needs to send.
"""
import secrets

from probekit import ProbeError, Unsupported
from probekit.rcon import Rcon
from probekit.views import CHAT, View


def prepare(context):
    if context.server.kind != "official":
        raise Unsupported("Circuit has no RCON listener")
    context.server.password = secrets.token_hex(16)
    context.server.settings["properties"]["broadcast-rcon-to-ops"] = True


def run(context):
    server, view = context.server, View(context)
    players = [server.join(name) for name in ("alice", "bob")]
    server.setup("op alice", "op bob", "scoreboard objectives add long dummy",
                 *(f"scoreboard players set player{i:03} long {i}" for i in range(32)),
                 'data modify storage t:long text set value "' + "é石" * 1200 + '"')
    view.both(players, CHAT)

    def refused():
        try:
            connection = Rcon(server.rcon_port, "intentionally-invalid")
        except ProbeError as error:
            return str(error)
        connection.close()
        return "accepted"

    context.case("negative control", refused)
    connection = server.rcon()

    def command(line):
        parts = connection.fragments(line)
        return {"text": b"".join(parts).decode("utf-8", "replace"), "parts": [part.hex() for part in parts],
                "operators": view.both(players, CHAT)}

    try:
        for line in ("list", "save-all flush", "scoreboard players list", "data get storage t:long text",
                     "execute as @a run data get storage t:long text"):
            context.case(line, lambda: command(line))
        try:
            answer = connection.command("stop")
        except (ProbeError, OSError) as error:
            answer = str(error)
        server.process.wait(timeout=90)
        context.case("stop", lambda: [answer, {p.name: p.timeline(CHAT | {"kick_disconnect"}) for p in players}])
    finally:
        connection.close()
