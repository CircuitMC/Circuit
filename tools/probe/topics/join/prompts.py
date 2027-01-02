# SPDX-License-Identifier: AGPL-3.0-only
"""The prompt of an offered pack as clients get it, for each way to write it in server.properties. Each starts the server anew."""
import json
from uuid import UUID

from probekit.views import varint

PACKETS = {"resource_pack_push", "add_resource_pack", "disconnect", "kick_disconnect", "login"}
PROMPTS = {
    "none": "",
    "bare words": "Take this pack",
    "quoted": json.dumps("Take this pack"),
    "text": json.dumps({"text": "Take this pack"}),
    "styled": json.dumps({"text": "Take", "color": "red", "bold": True, "extra": [{"text": " this", "italic": False}, " pack"]}),
    "list": json.dumps(["Take ", {"text": "this", "color": "#12ab00"}, " pack"]),
    "translated": json.dumps({"translate": "item.minecraft.stick", "with": ["a", {"text": "b"}], "fallback": "f"}),
    "key": json.dumps({"keybind": "key.jump"}),
    "older click": json.dumps({"text": "x", "clickEvent": {"action": "open_url", "value": "https://example.invalid/"}}),
    "newer click": json.dumps({"text": "x", "click_event": {"action": "open_url", "url": "https://example.invalid/"}}),
    "older hover": json.dumps({"text": "x", "hoverEvent": {"action": "show_text", "contents": "y"}}),
    "newer hover": json.dumps({"text": "x", "hover_event": {"action": "show_text", "value": "y"}}),
    "score": json.dumps({"score": {"name": "@s", "objective": "o"}}),
    "selector": json.dumps({"selector": "@a"}),
    "number": "5",
    "flag": "true",
    "empty object": "{}",
    "empty list": "[]",
    "empty text": json.dumps(""),
    "unknown field": json.dumps({"text": "x", "odd": 1}),
    "unknown color": json.dumps({"text": "x", "color": "odd"}),
    "loose": "{text:'x'}",
    "open": "{\"text\":\"x\"",
    "trailing": "{\"text\":\"x\"} y",
}


def run(context):
    server = context.server
    offer = UUID(context.data["world"]["properties"]["resource-pack-id"])
    reply = varint(context.version.name("configuration_input", "resource_pack")) + offer.bytes
    for number, (name, prompt) in enumerate(PROMPTS.items()):
        server.stop()
        server.settings["properties"] = {**context.data["world"]["properties"], "resource-pack-prompt": prompt}
        server.start()
        client = server.join(f"p{number}", want=PACKETS, timed=True, pack=[(reply + varint(state)).hex() for state in (3, 4, 0)])
        client._reply(90)   # in play, or sent away
        context.case(name, lambda: [row[2:] for row in client.timeline(PACKETS) if "login" not in row[2]])
