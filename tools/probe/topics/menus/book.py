# SPDX-License-Identifier: AGPL-3.0-only
"""Every display of the recipe book is placed once from an inventory that holds exactly one item for each
ingredient, always the first that the display names. A row gives the grid, the result and what the
inventory lost. Recipes for other workstations leave the grid alone. The order of the displays and their
groups are in the first case.
"""
from collections import Counter

from probekit.views import View, varint, window, wire

CASES = 50


def run(context):
    server, view = context.server, View(context)
    client = server.join("alice", want=["recipe_book_add"])
    server.setup("tick rate 100", "gamemode survival alice", "tp alice 0.5 -60 0.5", "setblock 0 -60 2 crafting_table",
                 "?recipe take alice *")
    server.step(2)
    view.read(client, set())
    server.setup("recipe give alice *")
    server.step(2)
    names = context.reports.names("item")
    shown = [entry["recipe"] for packet, data in view.read(client, {"recipe_book_add"}) for entry in data["entries"]]
    shown.sort(key=lambda entry: entry["displayId"])

    def wanted(entry):
        """One item name for each requirement, None when the display does not tell them."""
        found = []
        for need in entry.get("craftingRequirements") or []:
            if not need.get("ids"):
                return None
            found.append(names[need["ids"][0]])
        return found

    def label(entry):
        result = entry["display"]["data"]["result"]
        stack = result.get("data")
        if isinstance(stack, dict):
            stack = [stack.get("itemId"), stack.get("itemCount"), stack.get("components")]
        return [entry["displayId"], entry["category"], entry.get("group"), entry["display"]["type"], stack]

    def place(entry):
        needs = wanted(entry)
        if not needs:
            return [label(entry), needs]
        counts = Counter(needs)
        server.setup("?clear alice", *(f"item replace entity alice container.{index} with {name} {count}"
                                       for index, (name, count) in enumerate(sorted(counts.items()))))
        server.step(1)
        client.rows()
        client.use_on(0, -60, 2, face=2)
        menu = window(view.read(client, {"open_window"}))
        wire(client, "place_recipe", varint(menu) + varint(entry["displayId"]) + b"\0")
        slots, ghost = {}, False
        for packet, data in view.read(client, {"set_slot", "craft_recipe_response", "place_ghost_recipe"}):
            if packet == "set_slot":
                stack = data["item"]
                slots[data["slot"]] = [stack["itemId"], stack["itemCount"], stack.get("components", [])] if stack.get("itemCount") else []
            else:
                ghost = True
        client.close(menu)
        return [needs, slots, ghost]

    context.case("displays", lambda: [label(entry) for entry in shown])
    for begin in range(0, len(shown), CASES):
        part = shown[begin:begin + CASES]
        context.case(f"displays {begin} to {begin + len(part) - 1}", lambda: {str(entry["displayId"]): place(entry) for entry in part})
