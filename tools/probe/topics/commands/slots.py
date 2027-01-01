# SPDX-License-Identifier: AGPL-3.0-only
"""The five distinct stacks make the horse alias visible, even if it reports success without
touching the visible inventory. Compare the changed count, returned stacks and result score.
Adding a fraction to ten keeps negative rounding visible even when direct assignment empties
the stack. The add and replace controls distinguish floor, truncation and clamping.
"""
from probekit.exchange import Exchange
from probekit.scene import CHAT, WINDOW, inventory


def prepare(context):
    files = {"item_modifier:t/five.json": {"function": "minecraft:set_count", "count": 5}}
    for key in ("plus", "minus"):
        for action in ("set", "add"):
            files[f"item_modifier:t/{action}_{key}.json"] = {
                "function": "minecraft:set_count", "add": action == "add",
                "count": {"type": "minecraft:storage", "storage": "t:values", "path": key}}
    context.server.pack("modify", files)


def run(context):
    server = context.server
    client = server.join("alice")
    server.setup("tick rate 100", "op alice", "data merge storage t:values {plus:2.5d,minus:-2.5d}")
    exchange = Exchange(context, client)

    def alias():
        slots = ["player.cursor", *(f"player.crafting.{i}" for i in range(4))]
        stacks = ["stick 1", "stone 2", "dirt 3", "diamond 4", "emerald 6"]
        result = [exchange.say(f"item replace entity @s {slot} with {stack}", keep=CHAT | WINDOW)
                  for slot, stack in zip(slots, stacks)]
        for operation in ("execute if items entity @s horse.3 *", "item modify entity @s horse.3 t:five"):
            result.append(exchange.say(operation, keep=CHAT | WINDOW))
            result.extend(exchange.say(f"execute if items entity @s {slot} *") for slot in slots)
        client.close(0)
        result.append(exchange.view.read(client, WINDOW))
        result.append(inventory(server, "alice"))
        return result

    context.case("horse slot three", alias)

    def rounding(modifier):
        return [exchange.say("item replace entity @s hotbar.0 with stick 10"),
                exchange.say(f"item modify entity @s hotbar.0 t:{modifier}"),
                exchange.say("data get entity @s Inventory")]

    for name in ("set_plus", "set_minus", "add_plus", "add_minus"):
        context.case(name, lambda: rounding(name))
