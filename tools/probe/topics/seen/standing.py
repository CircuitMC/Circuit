# SPDX-License-Identifier: AGPL-3.0-only
"""Alice stands beside an armor stand, a dropped stone, a pig without a mind and one that wanders. Bob
joins for each case anew and does one thing. A row has the kinds that bob was shown before it and after.
"""
import time

from probekit.bare import Bare, Packets, f32, f64, unvar, varint


def run(context):
    server = context.server
    packets = Packets(context.reports)
    server.setup("fill -3 -61 -3 20 -61 20 stone")
    alice = Bare(server, packets, "alice")
    server.clients.append(alice)
    server.ask("tp alice 2.5 -60 0.5")
    marks = {}
    for n, kind in enumerate(("armor_stand", "item", "pig", "cow"), 1):
        marks[bytes([0] * 15 + [n])] = kind
        extra = {"item": ',Age:-32768,PickupDelay:32767,Item:{id:"minecraft:stone",count:1}', "pig": ",NoAI:1b"}.get(kind, "")
        server.setup(f"summon {kind} 4.5 -60 {2 * n}.5 {{UUID:[I;0,0,0,{n}]{extra}}}")

    def shown(client):
        found = []
        for _, name, fields in client.rows:
            if name == "add_entity":
                found.append(marks.get(unvar(fields)[1][:16], "alice"))
        return sorted(found)

    def visit(act):
        client = Bare(server, packets, "bob")
        server.clients.append(client)
        time.sleep(3)
        client.fence()
        before = shown(client)
        act(client)
        time.sleep(1)
        client.fence()
        result = {"before": before, "after": shown(client)}
        client.quit()
        time.sleep(.5)
        return result

    step = lambda client: client.send("move_player_pos", f64(.5, -60, .7) + b"\1")
    for name, act in (
            ("nothing", lambda client: None),
            ("a step", step),
            ("a turn", lambda client: client.send("move_player_rot", f32(40, 0) + b"\1")),
            ("a teleport to the place", lambda client: server.ask("tp bob 0.5 -60 0.5")),
            ("a teleport of 3 blocks", lambda client: server.ask("tp bob 0.5 -60 3.5")),
            ("alice steps", lambda client: alice.send("move_player_pos", f64(2.5, -60, .7) + b"\1")),
            ("the stand moves", lambda client: server.ask("tp @e[type=armor_stand] 4.6 -60 2.5")),
            ("the stand moves far", lambda client: server.ask("tp @e[type=armor_stand] 9.5 -60 2.5")),
            ("another column", lambda client: server.ask("tp bob 17.5 -60 0.5")),
            ("respawn", lambda client: (server.ask("kill bob"), client.send("client_command", varint(0))))):
        context.case(name, lambda: visit(act))
