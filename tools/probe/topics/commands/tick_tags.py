# SPDX-License-Identifier: AGPL-3.0-only
"""One world, started again with other tags. Every function adds a row to a log: who ran, the game time and the
time of day it saw. The order of the rows is the order of the runs.

`start` holds the first rows after a start, `order` ticks with a scheduled function, a repeating command block and
a command minecart. A frozen world must add nothing. In `limit` both functions of the tag have 7 or 30 lines, with a
chain limit of 10. The broken tags name a function that is missing, one that does not parse and one that a level
above two would need. `reload` is asked while the clock stands still, and rows before the step date the load.
"""
import time

from probekit import ProbeError, encounter

LOG = "storage t:log"


def row(who):
    return "\n".join([f'data modify {LOG} e append value {{w:"{who}"}}',
                      f"execute store result {LOG} e[-1].t int 1 run time query gametime",
                      f"execute store result {LOG} e[-1].d int 1 run time query daytime", ""])


def pack(server, tick, load, **functions):
    names = {
        "tick": row("tick"), "second": row("second"), "load": row("load"), "due": row("due"), "block": row("block"),
        "cart": row("cart"), "again": row("again") + "schedule function t:due 1t append\n",
        "where": f"execute summon marker run data modify {LOG} at set from entity @s Pos\nkill @e[type=marker]\n"
                 f"execute store success {LOG} self byte 1 if entity @s\n"
                 f"execute store success {LOG} over byte 1 if dimension overworld\n",
        "turned": f"execute summon marker run data modify {LOG} seen set from entity @s Rotation\nkill @e[type=marker]\n",
        "seven": row("seven") + row("seven").splitlines()[0] + "\n" + "\n".join(["time query day"] * 3) + "\n",
        "long": "".join(f'data modify {LOG} e append value {{w:"{n}"}}\n' for n in range(30)),
        "broken": row("broken") + "no such command\n", "high": row("high") + "tick query\n",
        "outer": f'data modify {LOG} e append value {{w:"outer"}}\nfunction t:long\n',
        **functions}
    server.pack("ticking", {"function_tag:minecraft/tick.json": {"values": tick}, "function_tag:minecraft/load.json": {"values": load},
                            **{f"function:t/{name}.mcfunction": text for name, text in names.items()}})


def prepare(context):
    context.server.patient = True    # the questions concern what earlier ticks left behind
    pack(context.server, ["t:tick", "t:second"], ["t:load"])


def run(context):
    server = context.server

    def rows():
        answer = server.ask(f"data get {LOG} e")
        if not any("has the following" in line for line in answer):
            return []
        return [[e["w"], e.get("t"), e.get("d")] for e in encounter.data(server, f"{LOG} e")]

    def clear():
        server.setup(f"data modify {LOG} e set value []")

    def dated(found):
        """Times from the first row on; two starts never have the same clock."""
        zero = found[0][1] if found else 0
        return [[w, None if t is None else t - zero, d] for w, t, d in found]

    def again(tick, load, **functions):
        server.stop()
        if server.kind == "circuit":
            server.operator = None
        pack(server, tick, load, **functions)
        server.start()
        server.freeze()
        if server.kind == "circuit":
            server.step(1)    # it may stop its clock before its first tick, the official servers never do

    context.case("start", lambda: dated(rows()[:5]))

    def order():
        server.setup("setblock 4 -61 4 redstone_block",
                     "setblock 4 -60 4 activator_rail[powered=true]",
                     'setblock 8 -60 8 repeating_command_block{auto:1b,Command:"function t:block"}',
                     'summon command_block_minecart 4.5 -60 4.5 {Command:"function t:cart"}')
        server.step(6)
        clear()
        server.setup("schedule function t:due 3t")
        server.step(6)
        return dated(rows())
    context.case("order", order)
    server.setup("setblock 8 -60 8 air", "kill @e[type=command_block_minecart]")
    server.step(2)

    def frozen():
        clear()
        time.sleep(1.5)
        still = len(rows())
        server.step(4)
        return {"frozen": still, "stepped": dated(rows())}
    context.case("freeze and step", frozen)

    def where():
        again(["t:where", "t:turned"], ["t:load"])
        result = []
        for command in ("setworldspawn 20 -60 9", "setworldspawn 20 -60 9 90"):
            server.setup(command)
            server.step(2)
            result.append(encounter.data(server, LOG))
            result[-1].pop("e", None)
        return result
    context.case("source", where)

    def limit():
        server.setup("gamerule maxCommandChainLength 10")
        again(["t:seven", "t:long", "t:seven"], ["t:load"])
        clear()
        server.step(2)
        result = dated(rows())
        server.setup("gamerule maxCommandChainLength 65536")
        return result
    context.case("limit", limit)

    def callers():
        """The same limit for a scheduled function, a command block and a typed command, 30 lines each, alone and by a tag."""
        again([], [])
        server.setup("gamerule maxCommandChainLength 10")
        result = {}
        for name in ("t:long", "t:outer"):
            clear()
            server.setup(f"schedule function {name} 1t")
            server.step(2)
            result["scheduled " + name] = [w for w, *_ in rows()]
            clear()
            server.setup(f'setblock 12 -60 8 command_block{{auto:1b,Command:"function {name}"}}')
            server.step(2)
            server.setup("setblock 12 -60 8 air")
            result["block " + name] = [w for w, *_ in rows()]
            clear()
            server.ask(f"function {name}")
            server.step(1)
            result["typed " + name] = [w for w, *_ in rows()]
        server.setup("gamerule maxCommandChainLength 65536")
        return result
    context.case("limit of other callers", callers)

    for name, tick in (("missing function", ["t:tick", "t:none", "t:second"]),
                       ("optional function", ["t:tick", {"id": "t:none", "required": False}, "t:second"]),
                       ("function with an error", ["t:tick", "t:broken", "t:second"]),
                       ("function above its level", ["t:tick", "t:high", "t:second"]),
                       ("named twice", ["t:tick", "t:second", "t:tick"]), ("empty", [])):
        def faulty():
            again(tick, ["t:load"])
            clear()
            server.step(2)
            return dated(rows())
        context.case(name, faulty)

    def loads():
        again(["t:tick"], ["t:load", "t:again"])
        first = dated(rows()[:6])
        clear()
        server.step(3)
        return {"start": first, "later": dated(rows())}
    context.case("load that schedules", loads)

    def reload():
        clear()
        server.setup("schedule function t:due 1t")
        server.reload()
        before = len(rows())
        server.reload()
        server.step(3)
        return {"before the step": before, "rows": dated(rows())}
    context.case("reload", reload)
