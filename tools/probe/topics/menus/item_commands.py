# SPDX-License-Identifier: AGPL-3.0-only
"""Item commands while the named player has a menu open.

The commands come from the console and the player is a client that never predicts what its clicks do, so the server
tells it every change. What is compared is the answer of each command and the view of the client after it.
"""
PLAYER = "alice"
HERE = (8, -40, 8)


class View:
    """What the server has told a client about its own slots, its open window and its cursor."""

    def __init__(self, items, menus):
        self.items, self.menus = items, menus
        self.own, self.window, self.cursor, self.menu, self.number = {}, {}, None, None, 0

    def stack(self, item):
        count = item.get("itemCount", 0) if item else 0
        return f"{self.items[item['itemId']]} {count}" if count else None

    def inventory(self, index, stack):
        """A slot by its number in the inventory: hotbar, main part, armor from the feet, offhand."""
        self.own[index + 36 if index < 9 else index if index < 36 else 44 - index if index < 40 else 45] = stack
        first = max(self.window, default=-1) + 1 - 36   # the menus end with the main part and the hotbar
        if self.menu and index < 36:
            self.window[first + (index + 27 if index < 9 else index - 9)] = stack

    def read(self, rows):
        for kind, packet, params in rows:
            if kind != "rx":
                continue
            if packet == "open_window":
                self.menu, self.number, self.window = self.menus[params["inventoryType"]], params["windowId"], {}
            elif packet == "close_window":
                self.menu, self.number, self.window = None, 0, {}
            elif packet == "window_items":
                side = self.window if params["windowId"] else self.own
                side.clear()
                side.update(enumerate(map(self.stack, params["items"])))
                self.cursor = self.stack(params["carriedItem"])
            elif packet == "set_slot":
                (self.window if params["windowId"] else self.own)[params["slot"]] = self.stack(params["item"])
            elif packet == "set_cursor_item":
                self.cursor = self.stack(params.get("contents", params.get("item")))
            elif packet == "set_player_inventory":
                self.inventory(params["slotId"], self.stack(params["contents"]))
        side = self.window if self.menu else self.own
        return {"menu": self.menu, "cursor": self.cursor, "slots": {str(k): v for k, v in sorted(side.items()) if v}}


def run(context):
    server, data = context.server, context.data
    client = server.join(PLAYER)
    view = View(context.reports.names("item"), context.reports.names("menu"))
    commands = data["defaults"]["commands"]
    x, y, z = HERE
    server.setup(f"gamemode survival {PLAYER}", f"fill {x - 2} {y - 1} {z - 2} {x + 2} {y - 1} {z + 4} stone")

    def scene(case, name):
        server.setup(f"?setblock {x} {y} {z} air", "?kill @e[type=item]", f"?clear {PLAYER}",
                     f"tp {PLAYER} {x + .5} {y} {z + 2.5} 180 0")
        if "block" in case:
            server.setup(f"setblock {x} {y} {z} {case['block']}")
        server.setup(f"item replace entity {PLAYER} hotbar.0 with dirt 5", f"item replace entity {PLAYER} hotbar.1 with stone 3",
                     f"item replace entity {PLAYER} inventory.4 with dirt 7", f"item replace entity {PLAYER} weapon.offhand with dirt 1")
        server.sprint(2)
        view.read(client.rows())
        if "block" in case:
            client.use_on(x, y, z, face=3)
        value = {"opened": view.read(client.rows())}
        for slot, button in case.get("clicks", ()):
            client.click(view.number, slot, button=button)
            value["clicked"] = view.read(client.rows())
        value["answer"] = server.ask(commands[name])
        server.sprint(2)
        value["after"] = view.read(client.rows())
        client.close(view.number)
        server.sprint(2)
        view.menu, view.number, view.window = None, 0, {}
        value["closed"] = view.read(client.rows())
        value["inventory"] = server.ask(f"data get entity {PLAYER} Inventory")
        return value

    for case in data["cases"]:
        for name in commands:
            context.case(f"{case['name']}: {name}", lambda: scene(case, name), case.get("requires", ()))
