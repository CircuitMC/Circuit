# SPDX-License-Identifier: AGPL-3.0-only
"""An unchanged title or profile beside a new custom name calls for two independent fields.
Compare property packets for cost, and ordered components on both the preview and the taken
item. Curses left after grinding are the ones to preserve. The stone and gold controls separate
admission by ingredient from choice of trim by component. No window, read-only window and a
working slot imply three different spectator policies.
"""
from probekit.scene import CHAT, WINDOW, View, inventory, player_slots, varint, window, wire


def run(context):
    server, version, view = context.server, context.version, View(context)
    client = server.join("alice")
    server.setup("tick rate 100", "tp alice 0.5 -60 0.5")
    server.step(3)

    def try_menu(block, stacks, rename=None, spectator=False):
        server.setup("gamemode survival alice", "?clear alice", "?kill @e[type=item]", "experience set alice 50 levels",
                     "?setblock 0 -60 2 air", f"setblock 0 -60 2 {block}", *player_slots("alice", stacks))
        if spectator:
            server.setup("gamemode spectator alice")
        server.step(2)
        client.rows()
        client.use_on(0, -60, 2, face=2)
        opened = view.read(client, WINDOW | CHAT)
        result = {"opened": opened}
        if not spectator or any(packet == "open_window" for packet, _ in opened):
            menu = window(opened)
            if spectator:
                # Try the populated hotbar first. Clicking only an empty slot is inconclusive.
                start = {"loom": 31, "grindstone": 30, "stonecutter": 29, "smithing_table": 31, "cartography_table": 30}
                result["attempt"] = [view.click(client, menu, slot) for slot in (start[block], 0)]
            else:
                output = 3 if block == "smithing_table" else 2
                result["inputs"] = []
                for index in range(len(stacks)):
                    for slot in (output + 28 + index, index):
                        result["inputs"].append([slot, view.click(client, menu, slot)])
                if rename:
                    name = rename.encode()
                    wire(client, "rename_item", varint(len(name)) + name)
                    result["renamed"] = view.read(client, WINDOW)
                result["take"] = view.click(client, menu, output)
                result["put"] = view.click(client, menu, output + 33)
            client.close(menu)
            result["close"] = view.read(client, WINDOW)
        result["after"] = inventory(server, "alice")
        result["levels"] = server.ask("experience query alice levels")
        return result

    for stack in ('written_book[written_book_content={title:"First",author:"alice",pages:[]}]',
                  'player_head[profile={name:"alice"}]', f'stick[item_name={version.text("First")}]'):
        context.case("rename " + stack.split("[")[0], lambda: try_menu("anvil", [stack], "Second"))

    def enchants(values):
        return "{levels:{" + values + "}}" if version.form("enchantments") == "levels" else "{" + values + "}"

    sword = "diamond_sword[enchantments=" + enchants("sharpness:2,unbreaking:1") + "]"
    book = "enchanted_book[stored_enchantments=" + enchants("sharpness:2,unbreaking:2,mending:1") + "]"
    helm = "iron_helmet[enchantments=" + enchants("binding_curse:1,protection:3,vanishing_curse:1") + "]"
    context.case("merge and rename", lambda: try_menu("anvil", [sword, book], "Second"))
    context.case("grind two curses", lambda: try_menu("grindstone", [helm]))
    for material in ("gold_ingot", 'gold_ingot[provides_trim_material="minecraft:iron"]',
                     'stone[provides_trim_material="minecraft:gold"]', "stone"):
        context.case("trim with " + material, lambda: try_menu("smithing_table", [
            "coast_armor_trim_smithing_template", "iron_chestplate", material]), ["trim_provider"] if "[" in material else [])
    for block in ("loom", "grindstone", "stonecutter", "smithing_table", "cartography_table"):
        context.case("spectate " + block, lambda: try_menu(block, ["stick"], spectator=True))
