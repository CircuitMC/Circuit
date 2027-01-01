# SPDX-License-Identifier: AGPL-3.0-only
"""A lower marker after a bad reload means fallback. No marker means the winner hides
the lower file even when invalid. An unchanged upper marker can mean a rejected reload,
so a separate generation stamp changes at every reload. Check both files after each repair.
"""
from probekit.exchange import Exchange

ADV = "advancement:t/value.json"
FN = "function:t/value.mcfunction"


def files(label):
    return {ADV: {"criteria": {label: {"trigger": "minecraft:impossible"}}},
            FN: f'data modify storage t:log winner set value "{label}"\n'}


def prepare(context):
    context.server.pack("lower", files("lower"))
    context.server.pack("upper", files("upper"))


def run(context):
    server = context.server
    alice = server.join("alice")
    server.setup("op alice", "tick rate 50")
    exchange = Exchange(context, alice)
    # Select priority explicitly. Reload completion is asynchronous.
    server.ask('datapack disable "file/upper"')
    server.reload()
    server.ask('datapack enable "file/upper" last')
    server.reload()

    def phase(number, override):
        server.pack("upper", {**files("upper"), **override,
                              "function:t/stamp.mcfunction": f"return {number}\n"})
        server.reload()
        server.step(3)
        return [exchange.say(line) for line in ("datapack list enabled", "function t:stamp",
                "data remove storage t:log winner", "function t:value", "data get storage t:log winner",
                "advancement revoke @s only t:value", "advancement grant @s only t:value upper",
                "advancement grant @s only t:value lower")]

    for n, (title, change) in enumerate((("healthy", {}), ("bad advancement", {ADV: "{"}),
                                        ("advancement repaired", {}), ("bad function", {FN: "say a\nnope\n"}),
                                        ("function repaired", {})), 1):
        context.case(title, lambda: phase(n, change))
