# SPDX-License-Identifier: AGPL-3.0-only
"""Capture the source's instruction separately from destination admission. Run two worlds
sequentially on distinct ports. Replay the same transfer intention against both policies,
with a normal login as control. Refusal before compression distinguishes an early gate
from configuration failure. Compare server links, brand and continued play after a custom
channel. No cookie exchange can be inferred from an absent cookie request.
"""
from probekit import ProbeError, server as servers
from probekit.scene import varint, wire

KEEP = {"transfer", "set_protocol", "success", "login", "compress", "disconnect", "kick_disconnect",
        "server_links", "custom_payload", "cookie_request", "store_cookie", "finish_configuration"}


def run(context):
    host = context.server
    port = servers.free_port()

    def outgoing():
        traveler = host.join("alice", timed=True)
        answer = host.ask(f"transfer 127.0.0.1 {port} alice")
        host._reach(host.game_time() + 5, 10)
        return {"reply": answer, "port": port, "source": traveler.timeline(KEEP)}

    context.case("source", outgoing)
    host.stop()
    host.port = port
    host.world = host.directory / "Destination"
    properties = host.settings["properties"]
    properties.update({"level-name": "Destination", "bug-report-link": "https://example.invalid/destination"})

    def arrival(transfer):
        client = host.join("alice", timed=True, transfer=transfer, refusal=True, timeout=30)
        try:
            rows = client.timeline(KEEP)
            if transfer and not any(way == "tx" and name == "set_protocol" and data["nextState"] == 3
                                    for _, way, name, data in rows):
                raise ProbeError("client did not request a transfer")
            return {"packets": rows, "joined": client.entity is not None}
        finally:
            client.quit()
            host._reach(host.game_time() + 4, 10)

    for enabled in (False, True):
        properties["accepts-transfers"] = enabled
        host.start()
        context.case(f"transfer enabled {enabled}", lambda: arrival(True))
        context.case(f"ordinary enabled {enabled}", lambda: arrival(False))
        if not enabled:
            host.stop()

    def payload(channel, body):
        client = host.join("bob", timed=True)
        fields = varint(len(channel)) + channel + body
        wire(client, "custom_payload", fields)
        host._reach(host.game_time() + 10, 10)
        result = {"sent": fields.hex(), "packets": client.timeline(KEEP), "remaining": host.ask("list")}
        client.quit()
        host._reach(host.game_time() + 4, 10)
        return result

    context.case("brand", lambda: payload(b"minecraft:brand", b"\x05probe"))
    context.case("unknown", lambda: payload(b"lab:control", b"probe"))
