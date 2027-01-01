# SPDX-License-Identifier: AGPL-3.0-only
"""Compare complete registries and tags before travel. Absent definitions indicate shared
data only if the client selected the corresponding pack. Compare actual dimension ids on
login and respawn with the entries each client received. A refusal is different from a
fallback that enters play but cannot follow a dimension change.
"""
from probekit import ProbeError
from probekit.scene import varint

PACKETS = {"select_known_packs", "known_packs", "registry_data", "tags", "update_tags", "finish_configuration",
           "custom_payload", "server_links", "login", "respawn", "position", "disconnect", "kick_disconnect"}


def prepare(context):
    context.server.pack("overlay", {"block_tag:lab/ground.json": {"values": ["minecraft:stone"]}})


def selection(version, choice):
    fields = varint(version.name("configuration_input", "select_known_packs"))
    if choice == "empty":
        return fields + b"\x00"
    release = version.client_version if choice == "matching" else "wrong"
    return fields + b"\x01" + b"".join(varint(len(s)) + s for s in [b"minecraft", b"core", release.encode()])


def run(context):
    server = context.server
    server.setup("tick rate 50")

    def trip(name):
        packet = selection(context.version, name)
        client = server.join(name, want=PACKETS, selection=packet, refusal=True)
        try:
            positions = []
            if client.entity is not None:
                server.setup(f"gamemode creative {name}")
                for dimension, y in (("the_nether", 150), ("the_end", 90), ("overworld", -60)):
                    server.ask(f"execute in {dimension} run tp {name} 0.5 {y} 0.5")
                    server.step(10)
                    positions.append(server.ask(f"data get entity {name} Dimension"))
            rows = client.timeline(PACKETS)
            if not any(way == "tx" and contents == packet.hex() for _, way, _, contents in rows):
                raise ProbeError("the scripted client did not send the requested pack selection")
            return {"dimensions": positions, "packets": [row[1:] for row in rows]}
        finally:
            client.quit()

    for choice in ("empty", "wrong", "matching"):
        context.case(choice, lambda: trip(choice))
