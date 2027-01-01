# SPDX-License-Identifier: AGPL-3.0-only
"""Walks through everything the stonecutter, the smithing table, the loom and a pot's four sides accept.
A row holds the result stack of each choice, in the order of the buttons. Names follow the item registry
of the release, so a missing item or recipe shows as a missing row.
"""
from probekit.views import View, player_slots, window

ARMOR = ("leather_helmet", "chainmail_chestplate", "iron_leggings", "golden_boots", "diamond_chestplate", "netherite_helmet", "turtle_helmet", "elytra")
UPGRADED = ("diamond_sword", "diamond_pickaxe", "diamond_axe", "diamond_shovel", "diamond_hoe", "diamond_helmet", "diamond_chestplate",
            "diamond_leggings", "diamond_boots", "iron_sword", "netherite_axe", "diamond_horse_armor")
MATERIALS = ("amethyst_shard", "copper_ingot", "diamond", "emerald", "gold_ingot", "iron_ingot", "lapis_lazuli", "netherite_ingot", "quartz",
             "redstone", "resin_brick", "nether_star", "stick")


def run(context):
    server, view = context.server, View(context)
    client = server.join("alice")
    items = sorted(context.reports.names("item").values())
    server.setup("tick rate 100", "gamemode survival alice", "tp alice 0.5 -60 0.5")
    server.step(2)

    def opened(block, stacks):
        server.setup("?clear alice", "?setblock 0 -60 2 air", f"setblock 0 -60 2 {block}", *player_slots("alice", stacks))
        server.step(2)
        client.rows()
        client.use_on(0, -60, 2, face=2)
        return window(view.read(client, {"open_window"}))

    def slot(rows, number):
        """What the last packet for a slot says, None without one."""
        found = None
        for packet, data in rows:
            if packet == "set_slot" and data["slot"] == number:
                found = plain(data["item"])
        return found

    def plain(stack):
        if not stack or not stack.get("itemCount"):
            return []
        return [stack["itemId"], stack["itemCount"], stack.get("components", [])]

    def choices(menu, result):
        found = []
        for button in range(64):
            client.send("enchant_item", windowId=menu, enchantment=button)
            now = slot(view.read(client, {"set_slot"}), result)
            if now is None or now == []:
                break
            found.append(now)
        return found

    def cut():
        found = {}
        for item in items:
            if any(part in item for part in ("stone", "slate", "tuff", "brick", "copper", "quartz", "purpur", "prismarine", "andesite", "diorite",
                                             "granite", "basalt", "end_", "mud", "resin")):
                menu = opened("stonecutter", [item])
                client.click(menu, 29, 0, 1)
                if got := choices(menu, 1):
                    found[item] = got
                client.close(menu)
        return found

    def forge(template, base, addition):
        menu = opened("smithing_table", [template, base, addition])
        rows = []
        for index in range(3):
            rows += view.click(client, menu, 31 + index, 0, 1, {"set_slot"})
        preview = slot(rows, 3)
        taken = slot(view.click(client, menu, 3, 0, 1, {"set_slot"}), 39) if preview else None
        client.close(menu)
        return [preview, taken]

    def weave(pattern, banner="white_banner"):
        menu = opened("loom", [banner, "red_dye"] + [pattern] * bool(pattern))
        for index in range(3 if pattern else 2):
            client.click(menu, 31 + index, 0, 1)
        rows = view.read(client, {"set_slot"})
        result = {"alone": slot(rows, 3), "choices": choices(menu, 3)}
        client.close(menu)
        return result

    def pot(sides):
        menu = opened("crafting_table", sides)
        rows = []
        for index, cell in enumerate((2, 4, 6, 8)):
            rows += view.click(client, menu, cell, index, 2, {"set_slot"})
        client.close(menu)
        return slot(rows, 0)

    context.case("stonecutter", cut)
    templates = [name for name in items if name.endswith("_armor_trim_smithing_template")]
    context.case("patterns", lambda: {name: forge(name, "iron_chestplate", "emerald") for name in templates})
    context.case("materials", lambda: {name: forge("coast_armor_trim_smithing_template", "iron_chestplate", name)
                                       for name in MATERIALS if name in items})
    context.case("armor", lambda: {name: forge("wild_armor_trim_smithing_template", name, "quartz") for name in ARMOR})
    trim = "iron_chestplate[trim={pattern:coast,material:%s}]"
    context.case("trimmed before", lambda: {name: forge("coast_armor_trim_smithing_template", trim % name, "diamond") for name in ("diamond", "gold")})
    context.case("upgrades", lambda: {name: forge("netherite_upgrade_smithing_template", name + "[repair_cost=3]", "netherite_ingot") for name in UPGRADED})
    context.case("loom", lambda: {name or "none": weave(name) for name in [None] + [name for name in items if name.endswith("banner_pattern")]})
    layers = ",".join('{pattern:"cross",color:"red"}' for _ in range(6))
    context.case("loom with six layers", lambda: weave(None, f"blue_banner[banner_patterns=[{layers}]]"))
    context.case("loom with five layers", lambda: weave("creeper_banner_pattern", f"blue_banner[banner_patterns=[{layers[:-30]}]]"))
    sherds = [name for name in items if name.endswith("_pottery_sherd")]
    context.case("sherds", lambda: {name: pot([name, "brick", sherds[index - 1], "brick"]) for index, name in enumerate(sherds)})
