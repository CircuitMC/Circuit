# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 2718, eight fresh animals per case. Compare the stacks, love, health, sitting and gear
on successive clicks. Consumption alone need not imply healing or breeding. For a full inventory
a product replacing the last container, appearing loose or missing entirely means three distinct
delivery rules. Compare creative and spectator input and what the second player hears.
"""
from probekit import field
from probekit.stage import Stage


def prepare(context):
    field.prepare(context, ("Pos", "Health", "InLove", "Sitting", "Age", "Inventory", "SelectedItem", "Item",
                            "stew_effects", *field.GEAR), selectors=("@e[tag=subject]", "@e[type=item]"), events=True)


def run(context):
    s = context.server
    stage = Stage(context, "alice", "bob")
    alice, bob = stage.players.values()
    s.setup("tick rate 200", "gamemode spectator bob", "tp bob 3 -60 1", "tag alice add subject", "tag alice add player")

    def clicks(kind, item, health, mode="survival", full=False):
        field.clear(s)
        s.setup("?clear alice", f"?gamemode {mode} alice", "tp alice 0.5 -60 0.5")
        if full:
            s.setup(*(f"item replace entity alice container.{i} with stone 64" for i in range(36)))
        stage.hold("alice", item)
        fields = 'Tags:["subject","animal"],' + health + ('Type:"brown",' if kind == "mooshroom" else "")
        handle = stage.summon(kind, .5, -60, 2.5, fields + 'attributes:[{id:"minecraft:movement_speed",base:0}]')
        s.step(2)
        target = stage.id(handle)
        actions = {tick: lambda: field.interact(alice, target) for tick in ((1,) if full else (1, 4, 7))}
        return field.measure(context, 12, viewers=(alice, bob), actions=actions, subject=True)

    for i in range(8):
        for kind, item in (("wolf", "beef"), ("wolf", "cooked_beef"), ("panda", "bamboo")):
            for health in ("", "Health:2f,"):
                context.case(f'{kind} {item} {"hurt" if health else "healthy"} {i}',
                             lambda: clicks(kind, item + " 4", health))
        for kind, item in (("goat", "bucket"), ("mooshroom", "bowl")):
            for count in (1, 2):
                for mode in ("survival", "creative", "spectator"):
                    context.case(f"{mode} {kind} {count} {item} {i}",
                                 lambda: clicks(kind, f"{item} {count}", "", mode, True))
