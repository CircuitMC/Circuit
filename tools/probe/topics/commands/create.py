# SPDX-License-Identifier: AGPL-3.0-only
"""An immediate listing implies in-memory discovery. A change only on reload or a restart
dates rescanning. Compare directory names and exact metadata bytes after every attempt.
The invalid name uses a forbidden character without a path separator.
"""
from probekit.exchange import Exchange


def run(context):
    server = context.server

    def enter(create):
        client = server.join("alice")
        server.setup("op alice", "tick rate 50")
        return Exchange(context, client, create=create)

    def tree():
        root = server.world / "datapacks"
        return {p.relative_to(root).as_posix(): p.read_bytes().hex() if p.is_file() else "directory"
                for p in sorted(root.rglob("*"))}

    def show():
        return {"enabled": exchange.say("datapack list enabled"), "available": exchange.say("datapack list available"),
                "files": tree()}

    def create(name):
        result = exchange.say(f'datapack create "{name}" "Test pack"')
        return {**result, **show()}

    exchange = enter(True)
    context.case("empty", show)
    for label, name in (("first", "demo"), ("again", "demo"), ("invalid", "bad?name")):
        context.case(label, lambda: create(name))
    context.case("reload", exchange.reload)
    context.case("after reload", show)
    server.stop()
    server.start()
    server.freeze()
    exchange = enter(False)
    context.case("after restart", show)
