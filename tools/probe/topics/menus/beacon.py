# SPDX-License-Identifier: AGPL-3.0-only
"""The beacon window: paying, valid and invalid choices, what is stored, consumed and sent.

The clock runs. The beacon's own four-second cycle can fall into a case, but it changes nothing of what is
recorded: effects are read only when every effect that is not renewed has expired.
"""
import re

from probekit.probes import capture

PLAYER = "alice"
SHOWN = ("open_window", "window_items", "set_slot", "craft_progress_bar", "close_window")


def slot(item, items):
    count = item.get("itemCount", 0)
    return [items[item["itemId"]], count] if count else None


def window_rows(rows, items, menus):
    """What the server says about the window, with names for numbers and without the window's number."""
    result = []
    for kind, packet, params in rows:
        if kind != "rx" or packet not in SHOWN:
            continue
        if packet == "open_window":
            result.append(["open", menus[params["inventoryType"]]])
        elif packet == "window_items":
            result.append(["items", {str(number): slot(item, items) for number, item in enumerate(params["items"])
                                     if slot(item, items)}, slot(params["carriedItem"], items)])
        elif packet == "set_slot":
            result.append(["slot", params["slot"], slot(params["item"], items)])
        elif packet == "craft_progress_bar":
            result.append(["property", params["property"], params["value"]])
        else:
            result.append(["close"])
    return result


def run(context):
    server, data = context.server, context.data
    items, menus = context.reports.names("item"), context.reports.names("menu")
    effects = {name: number for number, name in context.reports.names("mob_effect").items()}
    client = server.join(PLAYER)

    def rows():
        return window_rows(client.rows(), items, menus)

    def read(target, path):
        """The value at a path of a block or entity, or None."""
        answer = server.ask(f"data get {target} {path}")
        match = re.search(r"has the following (?:entity|block) data: (.*)$", answer[0]) if answer else None
        return match.group(1) if match else None

    def choose(case, parts):
        level = case["level"]
        server.setup("?kill @e[type=item]", "?fill 0 -44 0 16 -41 16 stone",
                     *(f"?fill {8 - k} {-40 - k} {8 - k} {8 + k} {-40 - k} {8 + k} iron_block" for k in range(1, level + 1)),
                     "?setblock 8 -40 8 air", f"setblock 8 -40 8 beacon{case.get('beacon', '')}", f"?clear {PLAYER}",
                     f"?effect clear {PLAYER}", f"tp {PLAYER} 8.5 -41 11.5", "?fill 8 -41 11 8 -41 11 air",
                     "?setblock 8 -42 11 stone")
        server.sprint(data["defaults"]["cycle_ticks"])
        if case["pay"]:
            server.setup(f"item replace entity {PLAYER} hotbar.0 with {case['pay']}")
        client.rows()
        client.use_on(8, -40, 8, face=3)
        received = client.rows()
        value = {"opened": window_rows(received, items, menus), "payment": []}
        window = next((params["windowId"] for kind, packet, params in received if packet == "open_window"), None)
        if window is None:
            return value
        for step in data["defaults"]["payments"][case["how"]] if case["pay"] else ():
            client.click(window, **step)
            value["payment"] += rows()
        client.send("set_beacon_effect", primary_effect=effects.get(case["primary"]),
                    secondary_effect=effects.get(case["secondary"]))
        value["choice"] = rows()
        parts["stored"] = capture(lambda: {path: read("block 8 -40 8", path)
                                           for path in ("Levels", "primary_effect", "secondary_effect")})
        client.close(window)
        client.rows()
        parts["inventory"] = capture(lambda: {"slots": read(f"entity {PLAYER}", "Inventory")})
        parts["dropped"] = capture(lambda: sorted(line.split(": ", 1)[1] for line in server.ask(
            "execute as @e[type=item] run data get entity @s Item") if ": " in line))
        # Longer than any effect given before the choice lasts, so only effects that are renewed remain.
        server.sprint(data["defaults"]["expiry_ticks"])
        parts["effects"] = capture(lambda: sorted(
            re.findall(r'id: "minecraft:(\w+)"', read(f"entity {PLAYER}", "active_effects") or "")))
        return value

    for case in data["cases"]:
        fields, parts = {**data["defaults"]["case"], **case}, {}
        context.case(case["name"], lambda: choose(fields, parts), case.get("requires", ()))
        for part in ("stored", "inventory", "dropped", "effects"):
            if part in parts:
                context.case(f"{case['name']}: {part}", parts[part])
