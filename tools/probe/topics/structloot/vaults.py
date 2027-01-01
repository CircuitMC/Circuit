# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 1729. Copy a real ominous vault from a placed trial chamber,
without inventing config. Eight payouts per source with both keys, then
one peaceful, creative, death and mid-ejection restart each. If the accepted
key follows config rather than the state, keep both on import. Compare queue
order, paid UUIDs and retry debits to decide when a reward is committed.
"""
from itertools import product

from probekit import ProbeError
from probekit.containers import WATCH, contents
from probekit.scene import body, check, drops, packets, passed, restart
from probekit.stage import Stage

AT = "160 -60 2"
KEPT = "150 -60 -12"  # a copy of the generated vault, out of reach of the players


def find(s):
    """Filter into a cleared 32-cube, then bisect the first match. Leave the source untouched."""
    s.load(-128, -128, 127, 127)
    s.load(160, 0, 191, 31)
    s.setup("scoreboard objectives add locate dummy")
    placed = check(s.ask("place structure minecraft:trial_chambers 0 0 0"))

    def found(lo, hi):
        box = " ".join(map(str, lo + hi))
        s.setup("?fill 160 -60 0 191 -29 31 air",
                f"?execute store success score hit locate run clone {box} 160 -60 0 filtered vault[ominous=true]")
        return passed(s.ask("execute if score hit locate matches 1"))

    offsets = (0, -32, 32, -64, 64, -96, 96, -128)
    for y, x, z in product((-32, -64, 0, 32), offsets, offsets):
        lo, hi = [x, y, z], [x+31, y+31, z+31]
        if not found(lo, hi):
            continue
        for axis in range(3):
            while lo[axis] < hi[axis]:
                half = hi.copy()
                half[axis] = (lo[axis] + hi[axis]) // 2
                if found(lo, half):
                    hi = half
                else:
                    lo[axis] = half[axis] + 1
        source = " ".join(map(str, lo))
        if not passed(s.ask(f"execute if block {source} vault[ominous=true]")):
            raise ProbeError(f"lost generated vault at {source}")
        return {"placed": placed, "at": source, "source": lo, "block": contents(s, *lo)}
    raise ProbeError(f"no ominous vault in the trial chamber search volume: {placed}")


def run(context):
    s = context.server
    s.setup("tick rate 100")
    origin = {}

    def locate():
        origin.update(find(s))
        return origin
    context.case("generated source", locate)
    s.load(144, -16, 191, 31)
    if origin:
        s.load(origin["source"][0], origin["source"][2], origin["source"][0], origin["source"][2])
        s.setup(f"clone {origin['at']} {origin['at']} {KEPT}")
    s.setup("fill 156 -61 -1 165 -61 6 stone", "?fill 156 -60 -1 165 -54 6 air")
    stage = Stage(context, "alice", "bob")

    def trial(source, mode, n):
        nonlocal stage
        a, b = stage.players.values()
        s.setup("difficulty peaceful" if mode == "peaceful" else "difficulty normal",
                "gamemode creative alice" if mode == "creative" else "gamemode survival alice",
                "tp alice 160.5 -60 0.5", "tp bob 161.5 -60 0.5", "?clear alice", "?clear bob",
                "?kill @e[type=item]", f"?setblock {AT} air")
        if source:
            s.setup(f"clone {KEPT} {KEPT} {AT}")
        else:
            s.setup(f"setblock {AT} vault[ominous=true]")
        s.step(30)
        stage.read()

        def read():
            return {"vault": contents(s, 160), "drops": drops(s),
                    "hands": [body(s, name, "SelectedItem", optional=True) for name in stage.players],
                    "seen": {name: packets(context, rows, WATCH + ("spawn_entity", "entity_metadata"))
                             for name, rows in stage.read().items()}}

        def use(c, key):
            stage.hold(c.name, key + " 2")
            c.use_on(160, -60, 2, face=2)
            c.request(op="settle")
            return read()

        keys = ("trial_key", "ominous_trial_key")
        result = {"first": read(), "keys": [], "ticks": []}
        for key in keys[::1 - 2 * (n % 2)]:
            result["keys"].append([key, use(a, key)])
        last = None
        empty_since = None
        for t in range(1, 151):
            s.step()
            if t == 26 and mode == "death":
                s.setup("kill alice")
            if t == 32 and mode == "death":
                a.send("client_command", actionId="perform_respawn")
                a.request(op="settle")
                s.setup("tp alice 160.5 -60 0.5")
            if t == 30 and mode == "restart":
                result["stopped"] = read()
                restart(s)
                s.load(144, -16, 191, 31)
                stage = Stage(context, "alice", "bob")
                a, b = stage.players.values()
            state = read()
            if state != last:
                result["ticks"].append([t, state])
                last = state
            if state["vault"].get("server_data", {}).get("items_to_eject"):
                empty_since = None
            elif empty_since is None:
                empty_since = t
            elif t >= 65 and t - empty_since >= 24:
                break
        result["retry"] = [use(c, key) for c in (a, b) for key in keys]
        return result

    for source in (False, True):
        if source and not origin:
            continue
        for n, mode in enumerate(["survival"] * 8 + ["peaceful", "creative", "death", "restart"]):
            context.case(f"{'chamber' if source else 'state'} {mode} {n}", lambda: trial(source, mode, n))
