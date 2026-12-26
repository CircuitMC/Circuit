# SPDX-License-Identifier: AGPL-3.0-only
"""Where stacks go when their owner dies or leaves in the tick of a distant teleport, when /give stands in
reach of a hopper, and when a copying recipe makes more than the copied stack's own limit."""
import re

from probekit import ProbeError, nbt
from probekit.server import offline_uuid

FILL = "stone 64"


def name(number):
    """A player for each case: one who has died or was sent away does not meet the next one."""
    return f"owner{number}"


def act(number, case):
    x, z = case["at"]
    return [line.replace("${x}", str(x)).replace("${z}", str(z)).replace("alice", name(number)) for line in case["act"]]


def prepare(context):
    context.server.pack("probe", {f"function:probe/act{number}.mcfunction": "\n".join(act(number, case)) + "\n"
                                  for number, case in enumerate(context.data["cases"]) if "act" in case})


def run(context):
    server = context.server
    items = context.reports.names("item")
    server.rules(tile_drops=True)
    def slot(item):
        return [items[item["itemId"]], item["itemCount"]] if item.get("itemCount") else None

    def player(who):
        client = server.join(who)
        server.step(2)
        return client

    def leaves(client):
        client.quit()
        server.step(5)

    def read(command):
        return [line.split(": ", 1)[1] for line in server.ask(command) if "data: " in line]

    def lying(level):
        """Every loaded drop and orb: what, how many or how much, and the column."""
        dimension = f"execute in minecraft:{level} "
        drops = read(f"{dimension}as @e[type=item,distance=0..] run data get entity @s")
        orbs = read(f"{dimension}as @e[type=experience_orb,distance=0..] run data get entity @s")
        found = {}
        for text in drops:
            kind = re.search(r'id: "minecraft:(\w+)"', text).group(1)
            count = int(re.search(r"count: (\d+)", text).group(1))
            place = [float(value) for value in re.search(r"Pos: \[([^\]]*)\]", text).group(1).replace("d", "").split(",")]
            key = f"{kind} near {round(place[0] / 100) * 100} {round(place[2] / 100) * 100}"
            found[key] = found.get(key, 0) + count
        points = sum(int(re.search(r"Value: (\d+)", text).group(1)) * int(re.search(r"Count: (\d+)", text).group(1))
                     for text in orbs)
        return {"items": dict(sorted(found.items())), "experience": points}

    def leave(who, number, case):
        x, z = case["at"]
        level = case.get("level", "overworld")
        client = player(who)
        server.setup(f"gamemode survival {who}", f"execute in minecraft:overworld run tp {who} 8.5 -60 8.5", f"?clear {who}",
                     f"experience set {who} 0 levels", f"experience set {who} 0 points", f"experience set {who} 5 levels",
                     "?setblock 9 -60 9 air", "setblock 9 -60 9 chest{Items:[{Slot:0b,id:\"minecraft:diamond\",count:5}]}")
        server.step(5)
        for index in range(36 - case.get("free", 0)):
            place = f"hotbar.{index}" if index < 9 else f"inventory.{index - 9}"
            server.setup(f"item replace entity {who} {place} with {FILL}")
        client.rows()
        # Three emeralds wait in the player's own grid, then the diamonds of the chest are lifted.
        server.setup(f"?item replace entity {who} hotbar.8 with emerald 3")
        server.step(2)
        client.click(0, 44)
        client.click(0, 1)
        client.rows()
        server.setup(f"?item replace entity {who} hotbar.8 with {FILL}" if not case.get("free") else "?seed")
        client.use_on(9, -60, 9, face=1)
        server.step(1)
        opened = [params["windowId"] for kind, packet, params in client.rows() if packet == "open_window"]
        if not opened:
            raise ProbeError("the chest did not open")
        client.click(opened[-1], 0)
        client.rows()
        held = read(f"data get entity {who} Inventory")
        server.setup("?seed")
        server.raw(f"function probe:act{number}")
        server.answers(["seed"])
        server.step(3)
        server.setup(f"execute in minecraft:{level} run forceload add {x} {z}")
        for _ in range(200):
            if "Test passed" in server.answers([f"execute in minecraft:{level} if loaded {x} 0 {z}"])[0]:
                break
        else:
            raise ProbeError("the destination did not load")
        server.step(10)
        value = {"slots before": len(re.findall(r"Slot:", held[0])) if held else 0, "after": lying(level)}
        if level != "overworld":
            value["left behind"] = lying("overworld")
        leaves(client)
        value["later"] = lying(level)
        root = nbt.read(server.world / "playerdata" / f"{offline_uuid(who)}.dat")
        total = {}
        for stack in root["Inventory"]:
            total[stack["id"]] = total.get(stack["id"], 0) + stack["count"]
        value["saved"] = {"items": dict(sorted(total.items())), "levels": root["XpLevel"], "health": root["Health"]}
        server.setup(f"?execute in minecraft:{level} run kill @e[type=item]", "?kill @e[type=item]",
                     f"?execute in minecraft:{level} run kill @e[type=experience_orb]", "?kill @e[type=experience_orb]",
                     f"execute in minecraft:{level} run forceload remove {x} {z}" if case["at"] != [8, 8] else "seed")
        return value

    def give(who, case):
        client = player(who)
        server.setup(f"gamemode survival {who}", "?fill 6 -60 8 10 -60 8 air", "?setblock 8 -61 8 stone", f"?clear {who}",
                     "?kill @e[type=hopper_minecart]", "?kill @e[type=item]")
        if case["cart"]:
            server.setup("setblock 7 -60 8 stone", "setblock 9 -60 8 stone", "setblock 8 -60 8 rail[shape=east_west]",
                         "summon hopper_minecart 8.5 -59.9375 8.5")
        else:
            server.setup("setblock 8 -61 8 hopper")
        server.setup(f"tp {who} 8.5 {-60 if case['cart'] else -60.3125} 8.5")
        server.step(3)
        if case.get("crouch"):
            client.sneak(True)
        client.rows()
        server.step(2)
        box = "entity @e[type=hopper_minecart,limit=1]" if case["cart"] else "block 8 -61 8"
        steps = []
        server.raw(f"give {who} {case['give']}")
        for _ in range(4):
            steps.append({"container": read(f"data get {box} Items"), "drops": lying("overworld")["items"],
                          "drop heights": read("execute as @e[type=item] run data get entity @s Pos")})
            server.step(1)
        total = sum(int(n) for n in re.findall(r"count: (\d+)", (read(f"data get entity {who} Inventory") or [""])[0]))
        leaves(client)
        return {"steps": steps, "player": total}

    def copy(who, case):
        client = player(who)
        server.setup(f"gamemode survival {who}", f"tp {who} 8.5 -60 8.5", f"?clear {who}", "?kill @e[type=item]",
                     "?setblock 9 -60 9 air", "setblock 9 -60 9 cartography_table")
        server.step(2)
        window, first = 0, 36
        if case.get("table"):   # which copies only a map that exists: the world's first one
            server.setup(f"item replace entity {who} hotbar.0 with map")
            client.rows()
            client.use(0, 0)
            server.step(2)
        for index, item in enumerate(case["grid"]):
            server.setup(f"item replace entity {who} hotbar.{index} with {item}")
        client.rows()
        if case.get("table"):
            client.use_on(9, -60, 9, face=1)
            server.step(1)
            window = [params["windowId"] for kind, packet, params in client.rows() if packet == "open_window"][-1]
            first = 30
        for index in range(len(case["grid"])):
            client.click(window, first + index)
            client.click(window, index if case.get("table") else index + 1)
        client.rows()
        server.step(2)
        client.rows()
        result = 2 if case.get("table") else 0
        client.click(window, result, **case["take"])
        if case.get("put"):
            client.click(window, first + 6)
        shown = [[params["windowId"] == window, params["slot"], slot(params["item"])] for kind, packet, params in client.rows()
                 if packet == "set_slot"]
        inventory = lambda: [re.sub(r"\s+", " ", text) for text in read(f"data get entity {who} Inventory")]
        value = {"shown": shown, "inventory": inventory()}
        leaves(client)
        client = player(who)
        value["after joining again"] = inventory()
        leaves(client)
        value["drops"] = lying("overworld")["items"]
        return value

    for number, case in enumerate(context.data["cases"]):
        job = {"leave": lambda: leave(name(number), number, case), "give": lambda: give(name(number), case),
               "copy": lambda: copy(name(number), case)}[case["kind"]]
        context.case(case["name"], job)
