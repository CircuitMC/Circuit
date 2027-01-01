# SPDX-License-Identifier: AGPL-3.0-only
"""A fixed pack id identifies this offer. No URL is opened. Compare the wait after no
answer or acceptance alone with explicit refusal and simulated completion. A missing
heartbeat with the pack still pending distinguishes configuration timeout from pack
refusal. Check the phase prefix on the last packet, including late acceptance into play.
"""
from uuid import UUID

from probekit import ProbeError
from probekit.views import varint

PACKETS = {"resource_pack_push", "resource_pack_send", "add_resource_pack", "resource_pack", "finish_configuration",
           "disconnect", "kick_disconnect", "login", "keep_alive", "custom_payload", "server_links", "success"}


def run(context):
    server = context.server
    offer = UUID(context.data["world"]["properties"]["resource-pack-id"])
    reply = varint(context.version.name("configuration_input", "resource_pack")) + offer.bytes
    clients = {}

    def result(client):
        rows = client.timeline(PACKETS)
        if not any(way == "rx" and "resource_pack" in name for _, way, name, _ in rows):
            raise ProbeError("no resource pack offer received")
        return rows

    for name, states, mode in (("complete", [3, 4, 0], "normal"), ("decline", [1], "normal"),
                               ("waiting", [], "normal"), ("accepted", [3], "normal"), ("silent", [], "missing"),
                               ("wrong", [], "wrong"), ("twice", [], "duplicate"), ("late", [], "normal")):
        replies = [(reply + varint(state)).hex() for state in states]
        clients[name] = server.join(name, want=PACKETS, timed=True, pack=replies,
                                    heartbeat={"delay": 18000 if name == "late" else 0, "mode": mode})
    server._reach(server.game_time() + 1100, 100)
    for name, client in clients.items():
        context.case(name, lambda: result(client))
