# SPDX-License-Identifier: AGPL-3.0-only
"""The console and then the operator alice type the commands that control the clock and the saves. A row holds the lines of
the console without their time and, for each player, the messages and the packets about the clock. bob is an operator too,
guest is not. The speed of a sprint is left out.
"""
import re
import struct
import time

from probekit.bare import Bare, Packets, network_nbt, text, unvar

COMMANDS = ("tick rate 30", "tick rate 20", "tick query", "tick step 3", "tick step stop", "tick freeze", "tick freeze", "tick query", "tick step 3",
            "tick step 200", "tick step stop", "tick sprint 4", "tick sprint 100000", "tick sprint stop", "tick sprint stop", "tick unfreeze", "tick unfreeze",
            "save-off", "save-off", "save-on", "save-on", "save-all", "save-all flush")


def run(context):
    server = context.server
    packets = Packets(context.reports)
    players = [Bare(server, packets, name) for name in ("alice", "bob", "guest")]
    server.clients += players
    server.setup("?op alice", "?op bob")
    time.sleep(.5)

    def told(client, begin):
        rows = []
        for _, name, fields in client.rows[begin:]:
            if name == "system_chat":
                rows.append(["chat", network_nbt(fields)[0]])
            elif name == "ticking_state":
                rows.append(["state", round(struct.unpack(">f", fields[:4])[0], 2), fields[4]])
            elif name == "ticking_step":
                rows.append(["step", unvar(fields)[0]])
        return rows

    def one(command, player):
        for client in players:
            client.fence()
        begin, lines = [len(client.rows) for client in players], len(server.lines)
        if player:
            player.send("chat_command", text(command))
        else:
            server.raw(command)
        time.sleep(2.5 if command.startswith("save-all") else 1)
        heard = []
        for line in server.lines[lines:]:
            line = re.sub(r"^\[[0-9:]+\] \[[^]]*\]: ", "", line)
            if "overloaded" not in line:
                heard.append(re.sub(r"\d+ ticks per second, or [0-9.]+ ms", "# ticks per second, or # ms", re.sub(r"\d+\.\d+ ?ms", "#ms", line)))
        return {"console": heard, **{client.name: told(client, at) for client, at in zip(players, begin)}}

    for who, player in (("console", None), ("alice", players[0])):
        for n, command in enumerate(COMMANDS):
            context.case(f"{who} {n}: {command}", lambda: one(command, player))
    context.case("alice: stop", lambda: one("stop", players[0]))
