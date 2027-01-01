# SPDX-License-Identifier: AGPL-3.0-only
"""One connection per height or exemption. Compare the last online ticks, especially 79 to 82.

A step in the kick time across the three gaps locates the floor support cutoff.
After levitation compare waiting with supplying fresh movement evidence. Count from
the first packet and from effect expiry. Only infer anything about missing neighbors
during turns where the loaded check fails. If the control disconnects too, inspect
the reason before attributing a disconnect to floating. Flight permission should be
tested independently of the abilities in the login packet.
"""
import json
import re

from probekit import ProbeError
from probekit.survival import Trial, move, passed, restart, score, value


def run(context):
    server = context.server
    trial = Trial(context, "watch", rate=20)

    def float_at(name, gap=5, levitate=False, again=False, edge=False):
        x = 511.75 if edge else .5
        y = -60 + gap
        neighbor = f"execute if loaded {512 if edge else 1} -60 0"
        client = server.join(name)
        try:
            before = passed(server.ask(neighbor))
            server.setup(f"tp {name} {x} {y} 0.5")
            login = trial.packets(client.rows())
            trial.events()
            if levitate:
                server.setup(f"effect give {name} levitation 1")
            server.setup("tick unfreeze")
            rows = []
            try:
                start = server.game_time()
                initial_turn = trial.clock(name)
                connected = True
                for i in range(context.data["defaults"]["turns"]):
                    sent = connected and (i == 0 or again and i == 24)
                    if sent:
                        client.batch(move(x, y, .5), move(x, y, .5))
                    tick, turn, online, loaded, pos, effects, _ = server.answers([
                        "time query gametime", f"scoreboard players get {name} turns",
                        f"execute if entity @a[name={name}]", neighbor,
                        f"data get entity {name} Pos", f"data get entity {name} active_effects",
                        f"say trial-{i}-end"], asking=True)
                    now = re.search(r"The time is (\d+)", " ".join(tick))
                    if not now:
                        raise ProbeError(f"no game time in {tick}")
                    row = {"tick": int(now[1]) - start, "turn": score(turn) - initial_turn, "sent": sent,
                           "online": passed(online), "loaded": passed(loaded)}
                    rows.append(row)
                    if not row["online"]:
                        # Keep the watcher sampling beyond the disconnect as well.
                        connected = False
                        continue
                    row.update(pos=value(pos, optional=True), effects=value(effects, optional=True))
            finally:
                server.freeze()
            result = trial.timeline(rows)
            if not rows[-1]["online"]:
                result["disconnect"] = [[key, data] for _, kind, key, data in
                                        map(json.loads, client.record.read_text().splitlines())
                                        if kind == "status" or key in ("kick_disconnect", "disconnect")]
            return {"before": before, "login": login, **result}
        finally:
            client.quit()

    for i, gap in enumerate((.612499, .6125, .612501, 5)):
        context.case(f"gap {gap}", lambda: float_at(f"gap{i}", gap))
    for again in (False, True):
        context.case(f"levitation fresh movement {again}", lambda: float_at(f"lev{int(again)}", levitate=True, again=again))
    context.case("neighbor at chunk seam", lambda: float_at("edge", edge=True))
    server.settings["properties"] = {"allow-flight": True}
    restart(server)
    trial.players["watch"] = server.join("watch")
    context.case("flight permitted", lambda: float_at("permitted"))
