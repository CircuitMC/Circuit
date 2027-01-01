# SPDX-License-Identifier: AGPL-3.0-only
"""An operator sets and locks the difficulty from the menu. Then the server starts again with the same
difficulty in its properties, with another one, and after the lock was taken off. A row has every
`change_difficulty` packet a player gets on joining or after an action, and the answer of `/difficulty`.
"""
from probekit.bare import Bare, Packets, varint


def run(context):
    server = context.server
    packets = Packets(context.reports)
    wide = context.version.can("test_blocks")

    def told(client, begin=0):
        client.fence()
        return [fields.hex() for _, name, fields in client.rows[begin:] if name == "change_difficulty"]

    def enter():
        client = Bare(server, packets, "alice")
        server.clients.append(client)
        return client

    def sends(client, name, value):
        begin = len(client.rows)
        client.send(name, varint(value) if wide and name == "change_difficulty" else bytes([value]))
        return {"told": told(client, begin), "console": server.ask("difficulty")}

    def again(difficulty):
        server.stop()
        server.settings["properties"]["difficulty"] = difficulty
        server.start()
        client = enter()
        return client, {"told": told(client), "console": server.ask("difficulty")}

    client = enter()
    context.case("join", lambda: told(client))
    context.case("easy", lambda: sends(client, "change_difficulty", 1))
    context.case("lock", lambda: sends(client, "lock_difficulty", 1))
    for name, difficulty in (("same properties", "normal"), ("other properties", "hard")):
        client, row = again(difficulty)
        context.case(name, lambda: row)
        context.case(name + ", menu", lambda: sends(client, "change_difficulty", 2))
    context.case("unlock", lambda: sends(client, "lock_difficulty", 0))
    client, row = again("easy")
    context.case("unlocked", lambda: row)
    context.case("unlocked, menu", lambda: sends(client, "change_difficulty", 2))
