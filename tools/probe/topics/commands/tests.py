# SPDX-License-Identifier: AGPL-3.0-only
"""Record the direct error as well as suggestions at levels one and two. Absence and a
recognized but incomplete root require different help and completion. Rotate in place
between two creations to separate nearest from aimed selection. Compare counts, blocks,
messages and stored results before and after stop, unload and restart. The only recorded
built-in instance is always_pass. A missing id is a lookup failure, never a failing test.
"""
from probekit.exchange import Exchange
from probekit.scene import BLOCK, CHAT, View

KEEP = BLOCK | CHAT | {"tab_complete", "test_instance_block_status"}


def run(context):
    server, view = context.server, View(context)
    has = context.version.can("game_tests")

    def enter(first):
        players = [server.join(name) for name in ("alice", "bob", "watch")]
        server.setup("tick rate 100", "gamemode creative alice", "tp alice 15.5 -60 8.5 0 0",
                     "tp bob 13.5 -60 8.5", "tp watch 16.5 -60 8.5")
        server.step(4)
        return players, Exchange(context, *players, create=first)

    players, exchange = enter(True)

    def root(sender):
        view.both(players, KEEP)
        rows = []
        for n, text in enumerate(("test", "test ", "test run ", "test run minecraft:", "test run #", "test run *", "test locate ")):
            sender.send("tab_complete", transactionId=90000 + n, text="/" + text)
            rows.append([text, view.both(players, KEEP)])
        for text in ("test", "test stop", "help test"):
            # Deliberately sent even where absent or hidden.
            sender.send("chat_command", command=text)
            rows.append([text, view.both(players, KEEP)])
        return rows

    for level, player in ((1, players[1]), (2, players[0])):
        context.case(f"permission {level}", lambda: root(player))
    if not has:
        return

    def test(command, ticks=2):
        result = exchange.say("test " + command, keep=KEEP)
        result["steps"] = []
        for tick in range(ticks):
            server.step()
            if any((rows := view.both(players, KEEP)).values()):
                result["steps"].append([tick + 1, rows])
        return result

    def selection(count):
        result = []
        for yaw in (0, 180):
            server.setup(f"tp alice 15.5 -60 8.5 {yaw} 15")
            result.append([yaw, test("pos"), test("locate minecraft:always_pass"), test("locate *")])
        return result

    for count in range(3):
        if count:
            server.setup(f"tp alice 15.5 -60 8.5 {180 if count == 2 else 0} 0")
            context.case(f"create {count}", lambda: test(f"create lab:room{count} 5 4 5"))
        context.case(f"selection {count}", lambda: selection(count))
    for cmd in ("run lab:missing", "run #lab:missing", "run minecraft:always_pass", "verify minecraft:always_pass",
                "run * 2 false 0 2", "stop", "runfailed", "resetclosest", "resetthese", "runthese"):
        context.case(cmd, lambda: test(cmd, 1 if cmd.startswith("run *") else 12))
    server.setup("forceload remove all", "execute in the_nether run tp alice 0.5 150 0.5",
                 "tp bob 2000.5 -60 0.5", "tp watch 2001.5 -60 0.5")
    for player in players:
        player.look(0, 0)
    server.step(400)
    context.case("unloaded", lambda: [server.ask("execute if loaded 16 -60 8"), test("pos")])
    server.stop()
    server.start()
    server.freeze()
    players, exchange = enter(False)
    for command in ("pos", "runfailed", "resetthese", "clearthese", "clearall 32"):
        context.case("reopened " + command, lambda: test(command))
