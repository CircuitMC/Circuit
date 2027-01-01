# SPDX-License-Identifier: AGPL-3.0-only
"""A second click that grows the same slots calls for a different placement rule from a refill.
Mixed wood shows whether each grid cell can choose its own species. A ghost without a slot change
leaves the ingredients alone. Keep the state ids, even for a full correction. A special recipe
without a display cannot be placed from the book. Compare the two flowers' previews, unlocks and
consumption effects. The map swap should be judged by all slots plus drops after closing.
"""
from probekit import ProbeError
from probekit.scene import BODY, WINDOW, View, check, inventory, player_slots, varint, window, wire

SHOWN = WINDOW | BODY | {"recipe_book_add", "recipe_book_remove", "advancements", "position", "system_chat"}


def display(rows):
    entries = [entry["recipe"] for packet, data in rows if packet == "recipe_book_add" for entry in data["entries"]]
    if not entries:
        return None
    if len(entries) == 1:
        for key in ("displayId", "recipeId", "id"):
            if isinstance(entries[0].get(key), int):
                return entries[0][key]
    raise ProbeError(f"cannot identify the single granted display in {entries!r}")


def run(context):
    server, view = context.server, View(context)
    client = server.join("alice", want=["recipe_book_add", "advancements"])
    server.setup("tick rate 100", "tp alice 0.5 -60 0.5", "setblock 0 -60 2 crafting_table")
    server.step(4)

    def read():
        return view.read(client, SHOWN)

    def scene(stacks, table=False, recipe=None, eat=False, fill=False):
        server.setup("?clear alice", "?kill @e[type=item]", "?effect clear alice", "?recipe take alice *",
                     *player_slots("alice", stacks))
        server.step(2)
        result = {"supplied": read()}
        if recipe:
            result["take"] = server.ask(f"recipe take alice minecraft:{recipe}")
            read()
            result["grant"] = server.ask(f"recipe give alice minecraft:{recipe}")
            result["unlocked"] = read()
            number = display(result["unlocked"])
            if number is None and not eat:
                raise ProbeError(f"no display for {recipe}: {result['grant']}")
        menu = 0
        if table:
            client.use_on(0, -60, 2)
            result["opened"] = read()
            menu = window(result["opened"])
        try:
            clicks = result["clicks"] = []
            if recipe:
                if number is not None:
                    for shift in ([False] if eat else [False, False, True]):
                        wire(client, "place_recipe", varint(menu) + varint(number) + bytes([shift]))
                        clicks.append(["shift" if shift else "place", read()])
            else:
                for index in range(len(stacks)):
                    for slot in (36 + index, 1 + index):
                        clicks.append([slot, view.click(client, menu, slot, keep=SHOWN)])
            if eat and (not recipe or number is not None):
                # Empty selected hotbar slot, then put the result there with key one.
                clicks.append(["take", view.click(client, menu, 0, 0, 2, SHOWN)])
                result["held"] = server.ask("data get entity alice SelectedItem")
            if not eat and not recipe:
                if fill:
                    server.setup(*[f"item replace entity alice container.{i} with dirt 64" for i in range(36) if i != 4])
                    result["filled"] = read()
                for slot in (0, 40):
                    clicks.append([slot, view.click(client, 0, slot, 4, 2, SHOWN), inventory(server, "alice")])
        finally:
            client.close(menu)
            result["closed"] = read()
        if "held" in result:
            server.setup("effect give alice hunger 2 255 true")
            server.step(45)
            client.use(0, 0)
            result["use"] = read()
            result["ticks"] = []
            for tick in range(1, 41):
                server.step()
                if rows := read():
                    result["ticks"].append([tick, rows])
            result["effects"] = check(server, "data get entity alice active_effects", "data get entity alice foodLevel")
        result["left"] = inventory(server, "alice")
        return result

    read()
    for table in (False, True):
        for recipe, stacks in (("stick", ["oak_planks 8"]), ("stick", ["oak_planks"]),
                               ("stick", ["oak_planks", "birch_planks"]), ("stick", ["oak_planks 3", "birch_planks 5"]),
                               ("oak_planks", ["oak_log 6"]), ("oak_planks", ["birch_log"])):
            name = f"{'table' if table else 'personal'} {recipe} from {', '.join(stacks)}"
            context.case(name, lambda: scene(stacks, table, recipe))
    for flower in ("dandelion", "poppy"):
        for method in ("hand", "book"):
            stacks = ["bowl", "red_mushroom", "brown_mushroom", flower]
            context.case(f"{flower} by {method}", lambda: scene(stacks, recipe="suspicious_stew" if method == "book" else None, eat=True))
    def chart():
        # Allocate a real map in this new world before testing a capped copy of id zero.
        server.setup("?clear alice", "item replace entity alice weapon.mainhand with map")
        server.step(2)
        read()
        client.use(0, 0)
        server.step(3)
        return [read(), server.ask("data get entity alice SelectedItem")]

    context.case("first chart", chart)
    for full in (False, True):
        context.case("map with " + ("full inventory" if full else "room"),
                     lambda: scene(["filled_map[map_id=0,max_stack_size=1]", "map"], fill=full))
