# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 1729, identical igloo seeds 5 and 17 on both halves. Swap the
first survival opener with and without Luck. A lost table or credit at the
spectator, blocked lid, hopper or break identifies the actual trigger. Compare
the halves with the two menus to infer ordering and access to a missing half.
Only count the detached test if its loaded witnesses are [true, false].
"""
from probekit.containers import IGLOO, WATCH, contents, dig, occupied, prepare
from probekit.scene import drops, packets, passed, samples, window
from probekit.stage import Stage


def run(context):
    s = context.server
    s.setup("tick rate 100")
    stage = Stage(context, "alice", "bob")
    a, b = stage.players.values()

    def place(double, seed):
        s.setup("?fill 14 -60 1 17 -58 3 air", "?fill 14 -61 1 17 -61 3 stone", "?kill @e[type=item]")
        for x, side in ([(15, "left"), (16, "right")] if double else [(15, "single")]):
            s.setup(f'setblock {x} -60 2 chest[facing=north,type={side}]{{LootTable:"{IGLOO}",LootTableSeed:{seed}L}}')

    def state():
        return [contents(s, x) for x in (15, 16)]

    def access(double, seed, method):
        stage.clear((15.5, .5), (16.5, .5))
        s.setup("gamemode spectator bob", "effect give alice luck infinite 3 true")
        place(double, seed)
        if method == "blocked":
            s.setup(f"setblock {16 if double else 15} -59 2 stone")
        if method == "hopper":
            s.setup("setblock 15 -61 2 hopper")
        if method == "break":
            s.setup("effect give alice haste infinite 255 true")
            stage.hold("alice", "diamond_axe")
        result = {"sealed": state(), "actions": []}

        slots = []

        def see(label):
            rows = stage.read()
            for r in rows.values():
                slots.extend(occupied(r, 54 if double else 27))
            result["actions"].append([label, state(), {n: packets(context, r, WATCH) for n, r in rows.items()},
                                      stage.events(), drops(s)])
            return {n: window(r) for n, r in rows.items()}

        if method == "break":
            dig(a, 15)
            see("broken")
        elif method == "hopper":
            result["pull"] = samples(s, 10, lambda t: [state(), contents(s, 15, -61)])
            see("automation")
        else:
            b.use_on(16 if double else 15, -60, 2, face=2)
            win = see("spectator")["bob"]
            if win is not None:
                b.close(win)
        if method != "break":
            s.setup("gamemode survival bob")
            first, other = (b, a) if method == "plain" else (a, b)
            first.use_on(15, -60, 2, face=2)
            one = see(first.name)[first.name]
            other.use_on(16 if double else 15, -60, 2, face=2)
            two = see(other.name)[other.name]
            if one is not None:
                first.click(one, slots[0] if slots else 0, mode=1)
                first.request(op="settle")
                s.step()
                see("transfer")
                first.close(one)
            if two is not None:
                other.close(two)
            s.setup("gamemode spectator bob")
            b.use_on(15, -60, 2, face=2)
            win = see("spectator again")["bob"]
            if win is not None:
                b.close(win)
        return result

    for double in (False, True):
        for method in ("plain", "luck", "blocked", "break", "hopper"):
            context.case(f"{'double' if double else 'single'} {method}",
                         lambda: [access(double, seed, method) for seed in (5, 17)])

    def detached():
        a.quit()
        b.quit()
        place(True, 5)
        s.setup("setblock 15 -61 2 hopper[enabled=false]", "setblock 14 -61 2 redstone_block",
                "forceload remove all", "forceload add -32 0")
        s.step(400)
        loaded = [passed(r) for r in s.answers([f"execute if loaded {x} -60 2" for x in (15, 16)], asking=True)]
        if loaded[0]:
            s.setup("setblock 14 -61 2 stone")
            s.step(12)
        pull = [contents(s, 15), contents(s, 15, -61)] if loaded[0] else []
        s.load(0, 0, 31, 15)
        return {"loaded": loaded, "west": pull, "returned": state()}
    context.case("unloaded half", detached)
