# SPDX-License-Identifier: AGPL-3.0-only
"""Cursor and grid drops in packet order locate overflow relative to motion and correction.
A filled slot after changing mode means drag permission survives the change. Compare both
halves' lid actions and wire power after each viewer leaves. Moving away may itself close
the menu, so record that before checking unload. Distinct payments show which player is
charged and whether death or removal releases the other stack under each inventory rule.
"""
from probekit.views import BLOCK, BODY, CHAT, GROUND, WINDOW, View, check, inventory, player_slots, window

KEEP = WINDOW | BODY | BLOCK | CHAT | {"position", "respawn"}


def run(context):
    server, view = context.server, View(context)
    a, b = server.join("alice"), server.join("bob")
    both = (a, b)
    server.setup("tick rate 100", "tp alice 0.5 -60 0.5", "tp bob 4.5 -60 0.5")
    server.step(4)

    def read():
        return view.both(both, KEEP)

    def close():
        server.setup(*player_slots("alice", ["emerald 2", "diamond 3"]))
        read()
        result = [view.click(a, 0, slot) for slot in (36, 1, 37)]
        server.setup(*player_slots("alice", ["stone 64"] * 36))
        result.append(read())
        a.batch(["position", {"x": .7, "y": -60, "z": .5, "flags": GROUND}], ["close_window", {"windowId": 0}])
        result.append(read())
        for _ in range(3):
            server.step()
            result.append([read(), inventory(server, "alice"), server.ask("data get entity alice Pos")])
        return result

    context.case("move and close with no room", close)

    def creative():
        server.setup("?clear alice", "?kill @e[type=item]", "gamemode creative alice", "give alice dirt 3")
        read()
        result = [view.click(a, 0, 36)]
        for button, slot in ((8, -999), (9, 9), (9, 10), (10, -999)):
            if slot == 10:
                server.setup("gamemode survival alice")
            result.append(view.click(a, 0, slot, button, 5))
        a.close(0)
        return [*result, read(), inventory(server, "alice")]

    context.case("creative fill becomes survival", creative)

    def chest(broken):
        # Far from spawn, so that leaving can really remove the player tickets.
        x = 1039
        server.load(x, 0, x + 1, 0)
        server.setup("?clear @a", "?kill @e[type=item]", "tp alice 1039.5 -60 2.5", "tp bob 1040.5 -60 2.5",
                     "?fill 1039 -60 -1 1040 -60 0 air",
                     "setblock 1039 -60 0 trapped_chest[facing=north,type=left]",
                     "setblock 1040 -60 0 trapped_chest[facing=north,type=right]",
                     "setblock 1039 -60 -1 redstone_wire", "setblock 1040 -60 -1 redstone_wire", "give alice stick 8")
        server.step(4)
        read()
        result, menus = [], []
        for client in both:
            client.use_on(x, -60, 0, face=3)
            rows = read()
            menus.append(window(rows[client.name]))
            result.append(rows)
        for slot, button, mode in ((81, 0, 0), (-999, 0, 5), (0, 1, 5), (27, 1, 5)):
            result.append(view.click(a, menus[0], slot, button, mode, KEEP))
        power = [f"execute if block {i} -60 -1 redstone_wire[power={n}]" for i in (1039, 1040) for n in range(3)]
        for tick in range(5):
            if tick == 1:
                server.setup(f"setblock {broken} -60 0 air destroy")
            if tick == 3:
                a.click(menus[0], -999, 2, 5, state=view.state.get((a, menus[0]), 0))
            server.step()
            result.append([tick, read(), check(server, *power), inventory(server, "alice", "bob")])
        server.setup("forceload remove 1039 0 1040 0", "tp alice 0.5 -60 0.5", "tp bob 4.5 -60 0.5")
        server.step(400)
        result.append([read(), check(server, "execute if loaded 1039 -60 0", "execute if loaded 1040 -60 0")])
        server.load(x, 0, x + 1, 0)
        server.setup("tp alice 1039.5 -60 2.5", "tp bob 1040.5 -60 2.5")
        server.step(4)
        result.append(read())
        for client, menu in zip(both, menus):
            client.close(menu)
            server.step()
            result.append([read(), check(server, *power, f"data get block {2079 - broken} -60 0"), inventory(server, "alice", "bob")])
        server.setup("forceload remove 1039 0 1040 0")
        return result

    for x in (1039, 1040):
        context.case(f"break {x} during a drag", lambda: chest(x))

    def beacon(keep):
        server.setup("tp alice 0.5 -60 2.5", "tp bob 1.5 -60 2.5", "?clear @a", "?kill @e[type=item]",
                     "spawnpoint bob 2 -60 2", "?fill -1 -61 -1 1 -61 1 iron_block", "setblock 0 -60 0 beacon",
                     f"gamerule keepInventory {str(keep).lower()}", "give alice diamond", "give bob emerald")
        server.step(165)
        read()
        result = []
        for client in both:
            client.use_on(0, -60, 0)
            rows = read()
            menu = window(rows[client.name])
            result.append([rows, view.click(client, menu, 28, mode=1)])
            if client is a:
                first = menu
        speed = next(i for i, name in view.names("mob_effect").items() if name == "speed")
        a.send("set_beacon_effect", primary_effect=speed, secondary_effect=None)
        result.append(read())
        a.close(first)
        for action in ("kill bob", "setblock 0 -60 0 air", "respawn"):
            if action == "respawn":
                b.send("client_command", actionId="perform_respawn")
            else:
                server.setup(action)
            for _ in range(2):
                server.step()
                result.append([read(), inventory(server, "alice", "bob"), server.ask("data get block 0 -60 0")])
        return result

    for keep in (False, True):
        context.case(f"payment and death keepInventory {keep}", lambda: beacon(keep))
