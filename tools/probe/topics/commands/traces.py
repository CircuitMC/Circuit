# SPDX-License-Identifier: AGPL-3.0-only
"""Read each file immediately, since names can repeat within one second. Compare direct
and stored forms. An untouched sentinel means no callback, distinct from failure or
return zero. The log locates nesting, failure and return boundaries, and a missing last
marker confirms early exit. A trace for a rejected macro is itself an observation.
"""
from probekit.exchange import Exchange


def prepare(context):
    context.server.pack("lab", {
        "function:lab/inner.mcfunction": 'data modify storage lab:log events append value "inner"\n'
                                          'execute if entity @e[type=pig]\nreturn 3\n',
        "function:lab/outer.mcfunction": 'data modify storage lab:log events append value "before"\n'
                                          'function lab:inner\nsetblock 0 -60 2 stone\nsetblock 0 -60 2 stone\n'
                                          'return 7\ndata modify storage lab:log events append value "after"\n',
        "function:lab/macro.mcfunction": "$say $(word)\n",
        "function_tag:lab/many.json": {"values": ["lab:outer", "lab:inner"]}})


def run(context):
    server = context.server
    alice, witness = server.join("alice"), server.join("observer")
    server.setup("op alice", "op observer", "tp alice 0.5 -60 0.5", "tick rate 50")
    exchange = Exchange(context, alice, witness)

    def trace(name, store):
        server.setup("?setblock 0 -60 2 air", "data modify storage lab:log events set value []")
        folder = server.directory / "debug"
        before = {p: p.stat().st_mtime_ns for p in folder.glob("debug-trace-*.txt")}
        result = exchange.say(f"debug function {name}", store)
        result["files"] = {p.name: p.read_text(encoding="utf-8") for p in folder.glob("debug-trace-*.txt")
                           if before.get(p) != p.stat().st_mtime_ns}
        result["effects"] = server.ask("data get storage lab:log events")
        result["stone"] = server.ask("execute if block 0 -60 2 stone")
        return result

    for name in ("lab:outer", "#lab:many", "lab:missing", "lab:macro"):
        for store in (False, True):
            context.case(name + (" stored" if store else " direct"), lambda: trace(name, store))
