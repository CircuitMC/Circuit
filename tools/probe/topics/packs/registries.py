# SPDX-License-Identifier: AGPL-3.0-only
"""The pack of `commands/talk_custom` in the configuration of two clients: one knows the game's own pack, one knows none.

`names` has the entries in the order that gives them their numbers. `data` has the definitions that were sent: of the
pack's own and replaced entries always, of the others only to the client without the pack, where a count is enough.
"""
import json
from pathlib import Path

from probekit.client import simple
from probekit.server import write_pack
from probekit.views import varint

PACKETS = {"select_known_packs", "registry_data", "tags", "feature_flags"}
PACK = json.loads((Path(__file__).parents[1] / "commands" / "talk_custom.json").read_text(encoding="utf-8"))["defaults"]["packs"]["lab"]


def prepare(context):
    write_pack(context.server.world / "datapacks" / "lab", "lab", context.version, PACK)


def run(context):
    replaced = {"minecraft:kebab", "minecraft:sharpness"}

    def visit(name, **options):
        client = context.server.join(name, want=PACKETS, **options)
        result = {"registries": [], "known": None}
        for way, packet, params in client.rows():
            packet = packet.rpartition(":")[2]
            if way != "rx":
                continue
            if packet == "select_known_packs":
                result["known"] = simple(params)
            elif packet == "feature_flags":
                result["flags"] = simple(params)
            elif packet == "registry_data":
                entries = params["entries"]
                own = [e for e in entries if not e["key"].startswith("minecraft:") or e["key"] in replaced]
                result["registries"].append({"id": params["id"], "names": [e["key"] for e in entries],
                                             "sent": sum(e.get("value") is not None for e in entries),
                                             "data": {e["key"]: simple(e.get("value")) for e in own}})
            elif packet == "tags" and "tags" not in result:
                result["tags"] = {group["tagType"]: {tag["tagName"]: tag["entries"] for tag in group["tags"]
                                                     if not tag["tagName"].startswith("minecraft:") or tag["tagName"] in (
                                                         "minecraft:in_enchanting_table", "minecraft:placeable",
                                                         "minecraft:bypasses_armor", "minecraft:pause_screen_additions")}
                                  for group in params["tags"] if group["tagType"] not in ("minecraft:block", "minecraft:item")}
        return result

    def selection(*packs):
        words = [word.encode() for pack in packs for word in ("minecraft", pack, context.version.client_version)]
        return (varint(context.version.name("configuration_input", "select_known_packs")) + varint(len(packs)) +
                b"".join(varint(len(word)) + word for word in words))

    context.case("knows the pack", lambda: visit("alice", selection=selection("core")))
    context.case("knows no pack", lambda: visit("bob", selection=selection()))
