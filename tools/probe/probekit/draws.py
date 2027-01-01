# SPDX-License-Identifier: AGPL-3.0-only
"""The three independent arms of the final talk_modify experiment."""
from .exchange import Exchange


def prepare(context):
    context.server.pack("draw", {"predicate:t/half.json": {"condition": "minecraft:random_chance", "chance": 0.5}})


def run(context):
    server = context.server
    alice = server.join("alice")
    server.setup("tick rate 100", "op alice")
    exchange = Exchange(context, alice)

    def trial(seed):
        answers = [exchange.say("item replace entity @s hotbar.0 with stick 64"),
                   exchange.say(f"random reset * {seed}")]
        if command := context.data["defaults"]["action"]:
            answers.append(exchange.say(command))
        answers.extend(exchange.say("random value 1..1000000") for _ in range(2))
        answers.append(exchange.say("data get entity @s Inventory"))
        return answers

    for sample in range(context.probe.samples):
        context.case("draw pair", lambda: trial(5 + sample), sample=sample)
