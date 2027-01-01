#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Plays campaigns on a real server with protocol clients and judges what is left at the end.

  campaign.py run short|journey|crowd|farms|explore --circuit PATH [--version 1.21.8] [--work DIR] [options]
"""
import argparse
import json
import re
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import host as hosts                                                          # noqa: E402
from probekit import ProbeError                                               # noqa: E402


class Campaign:
    def __init__(self, options, version, work):
        self.options, self.version, self.work = options, hosts.version_of(version), work
        self.failures, self.report, self.bots, self.host = [], {}, None, None

    def open(self, **settings):
        self.host = hosts.Host(self.options.server, self.version, self.work, self.options.circuit, self.options.seed,
                               **settings)
        return self.host

    def check(self, good, what):
        if not good:
            self.failures.append(what)
            print(f"  FAILED {what}", flush=True)

    def tell(self, *words):
        print(f"{self.host.clock():8.1f}", *words, flush=True)

    def compare(self, before, after, how):
        """A restart shows every player the same things again. Ground and bodies can move for a few ticks."""
        for name, was in before.items():
            now = after.get(name)
            if now is None:
                self.check(False, f"{how}: {name} does not come back")
                continue
            for key in ("dimension", "mode", "level", "inventory"):
                self.check(was[key] == now[key], f"{how}: {name} {key} was {was[key]}, is {now[key]}")
            off = max(abs(a - b) for a, b in zip(was["position"], now["position"]))
            self.check(off < 2, f"{how}: {name} stood at {was['position']}, is at {now['position']}")
            self.check(abs(was["food"] - now["food"]) <= 1, f"{how}: {name} food was {was['food']}, is {now['food']}")
            if off < 2:
                lost = {p: (kind, now["near"].get(p)) for p, kind in was["near"].items()
                        if now["near"].get(p) != kind and p in now["near"]}
                self.check(len(lost) <= 2, f"{how}: {len(lost)} blocks near {name} changed: {list(lost.items())[:4]}")

    def again(self, kill=False, players=True):
        """Ends the server, starts it again and compares what the players see."""
        how = "kill" if kill else "restart"
        before = self.bots.ask("survey")
        if kill:
            time.sleep(1.5)      # the log of inputs is synchronized once a second
            self.host.kill()
            self.bots.ask("leave")
        else:
            self.bots.ask("leave")
            self.host.stop()
        line = self.host.start()
        self.tell(f"{how}:", line)
        self.bots.ask("join")
        self.compare(before, self.bots.ask("survey"), f"{how} {len(self.host.runs) - 1}")

    def close(self):
        """The world must stop cleanly and open once more, and nothing on the way may have been a fault."""
        host = self.host
        if self.bots:
            host.measure()
            self.bots.ask("leave")
        host.stop()
        host.start()
        host.measure()
        host.stop()
        self.check(not host.faults, f"{len(host.faults)} faults, the first: {host.faults[:3]}")
        for n, run in enumerate(host.memory()):
            if "growth" in run:
                self.check(run["growth"] < self.options.growth, f"run {n} grows by {run['growth']} MiB an hour: {run}")

    def result(self):
        host = self.host
        return {"campaign": self.options.name, "server": self.options.server, "version": str(self.version),
                "identity": host.identity if host else None, "seed": self.options.seed,
                "seconds": host.clock() if host else 0, "failures": self.failures, **self.report,
                "runs": host.runs if host else [], "memory": host.memory() if host else [],
                "tick_ms": host.timing() if host else {}, "samples": host.samples if host else []}


def journey(run):
    """One player from the first tree to the dead dragon and the dead wither, with a restart or a crash after every stage."""
    host = run.open(settings={"view-distance": run.options.view or 8})
    run.bots = hosts.Bots(host, "journey.cjs", ["Pioneer"], enchantments=run.version.form("enchantments"), view=8)
    host.start()
    run.bots.ask("join")
    stages = run.bots.ask("names")
    if run.options.stages:
        stages = [name for name in stages if name in run.options.stages.split(",")]
    run.report["stages"] = {}
    for n, name in enumerate(stages):
        begin = host.clock()
        try:
            value = run.bots.ask("stage", timeout=3600, name=name)
        except ProbeError as error:
            run.check(False, str(error))
            host.alive()
            break
        value["seconds"] = round(host.clock() - begin, 1)
        run.report["stages"][name] = value
        run.tell(name, json.dumps(value))
        run.again(kill=n % 2 == 1)


def judge(run, part):
    """Players are allowed to die and to be told off in chat. Nobody may be thrown out or lose the connection."""
    did = run.report.setdefault("did", {})
    for key, value in part["did"].items():
        did[key] = did.get(key, 0) + value
    run.report["deaths"] = part["deaths"]
    run.check(not part["kicks"], f"{len(part['kicks'])} players lost the connection: {part['kicks'][:3]}")


def crowd(run):
    """Many players who wander, build, fight, ride, trade places and come and go in three dimensions, with restarts and crashes."""
    host = run.open(settings={"view-distance": run.options.view or 6, "enable-command-block": "true"}, flat=run.options.flat)
    run.bots = hosts.Bots(host, "crowd.cjs", [f"Guest{n}" for n in range(run.options.players)], view=run.options.view or 6)
    host.start()
    run.bots.ask("join", timeout=1800)
    parts = max(2, round(run.options.minutes / 10))
    for n in range(parts):
        part = run.bots.ask("play", timeout=run.options.minutes * 60 / parts + 600, each=15,
                            seconds=run.options.minutes * 60 / parts, churn=True)
        judge(run, part)
        run.tell(f"part {n + 1} of {parts}:", sum(part["did"].values()), "actions,", part["deaths"], "deaths,", host.measure())
        run.bots.ask("rest", timeout=900)
        run.again(kill=n % 2 == 1)


def farms(run):
    """Generations of fields, herds, villagers and machines, each a day long and followed by a restart or a crash."""
    host = run.open(flat=True, settings={"view-distance": run.options.view or 6, "simulation-distance": 6})
    run.bots = hosts.Bots(host, "farms.cjs", ["Ann", "Ben"])
    host.start()
    run.bots.ask("join")
    run.tell("built:", run.bots.ask("build"))
    run.report["generations"], last = [], None
    for n in range(run.options.generations):
        work = run.bots.ask("work", timeout=1200)
        day = 24000 if run.options.day is None else run.options.day
        host.ask(f"tick sprint {day}", r"[Ss]print.*(complete|finish)|Sprint completed", 7200)
        host.measure()
        state = run.bots.ask("count")
        run.report["generations"].append({"work": work, **state})
        run.tell(f"generation {n + 1}:", json.dumps(run.report["generations"][-1]))
        for kind, most in (("cow", 40), ("sheep", 40), ("pig", 40), ("chicken", 200), ("villager", 12), ("zombie", 60), ("iron_golem", 4),
                           ("item", 500), ("experience_orb", 200)):
            run.check(state["census"][kind] <= most, f"generation {n + 1}: {state['census'][kind]} {kind}")
        run.check(state["stock"]["belt"] == 5, f"generation {n + 1}: the belt holds {state['stock']['belt']} of 5 items")
        if last and day >= 24000:
            for name, amount in state["stock"].items():
                if name.startswith("canes") and last[name] < 1600:
                    run.check(amount > last[name], f"generation {n + 1}: {name} made nothing ({amount})")
        last = state["stock"]
        run.again(kill=n % 2 == 1)
        again = run.bots.ask("count")["stock"]
        run.check(all(again[k] >= v for k, v in last.items()), f"generation {n + 1}: the chests held {last}, now {again}")


def explore(run):
    """Players fly fixed lines over new ground and then back and forth over the same ground, where memory must stop growing."""
    lane, options = run.options.lane, run.options
    length = options.leg * 60 * options.speed
    host = run.open(settings={"view-distance": options.view or 6})
    names = [f"Scout{n}" for n in range(options.players)]
    run.bots = hosts.Bots(host, "crowd.cjs", names, view=options.view or 6)
    host.start()
    run.bots.ask("join", timeout=1800)
    run.bots.ask("order", lines=[f"gamemode creative {name}" for name in names])
    # New ground is made in the tick that asks for it, so they take their places one after another.
    for n, name in enumerate(names):
        run.bots.ask("ask", line=f"execute in overworld run tp {name} 0 130 {n * lane}", answer="Teleported")
        run.bots.ask("ask", line="execute if entity @a", answer="^Test passed")
    run.report["minutes"] = []

    def minute(leg, places):
        """`places` gives the distance along the line for every second. The ground left behind must be unloaded."""
        run.bots.ask("fly", each=1000, places=places, lane=lane)
        sample = {"leg": leg, "x": places[-1], **host.measure()}
        found = re.search(r"count: (\d+)", str(run.bots.ask("ask", line="execute if entity @e[type=!player]", answer="^Test (passed|failed)")))
        sample["entities"] = int(found[1]) if found else 0
        # A point of every line each 256 blocks. Those within 256 blocks of a player may be loaded.
        far = [(x, n * lane) for n in range(len(names)) for x in range(0, length, 256) if abs(x - places[-1]) > 256]
        sample |= {"far_loaded": run.bots.ask("loaded", places=far), "far_asked": len(far)}
        run.report["minutes"].append(sample)
        run.tell(json.dumps(sample))

    # Slowly over new ground, then four times as fast over the same.
    for leg in range(options.legs):
        line = list(range(0, length + 1, options.speed * (4 if leg else 1)))[1:]
        if leg % 2:
            line = [length - x for x in line]
        for at in range(0, len(line), 60):
            minute(leg, line[at:at + 60])
    for _ in range(5):
        minute("rest", [0] * 60)


def short(run):
    """About a minute: four players at play on a flat world, one restart, one crash and a day of a small farm."""
    run.options.players, run.options.minutes = 4, .5
    host = run.open(flat=True, settings={"view-distance": 4, "simulation-distance": 4})
    run.bots = hosts.Bots(host, "crowd.cjs", [f"Guest{n}" for n in range(4)], view=4)
    host.start()
    run.bots.ask("join", every=50)
    for n in range(2):
        judge(run, run.bots.ask("play", seconds=12, each=6))
        host.ask("tick sprint 600", r"[Ss]print.*(complete|finish)|Sprint completed", 300)
        run.bots.ask("rest")
        run.again(kill=n == 1)


CAMPAIGNS = {"short": short, "journey": journey, "crowd": crowd, "farms": farms, "explore": explore}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("action", choices=["run", "list"])
    parser.add_argument("name", nargs="?", choices=sorted(CAMPAIGNS))
    parser.add_argument("--server", choices=["circuit", "official"], default="circuit")
    parser.add_argument("--circuit", help="the circuit-server program")
    parser.add_argument("--version", action="append", help="a game version; default: both")
    parser.add_argument("--work", default=".local/campaign", help="directory of the worlds, logs and reports")
    parser.add_argument("--seed", type=int, default=20261223)
    parser.add_argument("--view", type=int, help="view distance of the server")
    parser.add_argument("--flat", action="store_true", help="let the crowd play on a flat world")
    parser.add_argument("--generations", type=int, default=6, help="days of the farms")
    parser.add_argument("--day", type=int, help="ticks of a generation, default 24000")
    parser.add_argument("--players", type=int, default=12)
    parser.add_argument("--minutes", type=float, default=60)
    parser.add_argument("--legs", type=int, default=6, help="how often the explorers fly along their lines")
    parser.add_argument("--leg", type=int, default=8, help="minutes of the first leg; the others are four times as fast")
    parser.add_argument("--speed", type=int, default=2, help="blocks a second of the explorers on the first leg")
    parser.add_argument("--lane", type=int, default=1024, help="blocks between the lines of two explorers")
    parser.add_argument("--growth", type=int, default=400, help="MiB an hour a run may still grow in its second half")
    parser.add_argument("--stages", help="only these stages of the journey, separated by commas")
    options = parser.parse_args()
    if options.action == "list":
        for name, play in CAMPAIGNS.items():
            print(f"{name:10} {play.__doc__.splitlines()[0]}")
        return 0
    if not options.name or options.server == "circuit" and not options.circuit:
        parser.error("name a campaign and the server program")
    bad = 0
    for version in options.version or ["1.21.4", "1.21.8"]:
        work = Path(options.work) / f"{options.name}-{options.server}-{version}-{time.strftime('%m%d-%H%M%S')}"
        run = Campaign(options, version, work)
        print(f"{options.name} {version} in {work}", flush=True)
        try:
            CAMPAIGNS[options.name](run)
            run.close()
        except (ProbeError, OSError) as error:
            run.failures.append(str(error))
            if run.host:
                run.failures += [line for line in run.host.faults if line not in run.failures][:5]
        finally:
            if run.bots:
                run.bots.close()
            if run.host:
                run.host.close()
        result = run.result()
        work.mkdir(parents=True, exist_ok=True)
        (work / "report.json").write_text(json.dumps(result, indent=1), encoding="utf-8")
        for failure in run.failures:
            print(f"  FAILED {failure[:1000]}")
        print(f"{'FAIL' if run.failures else 'PASS'} {options.name} {version}: {result['seconds']:.0f} s, "
              f"{len(result['runs'])} starts, tick {result['tick_ms']}, memory {result['memory'][-3:]}", flush=True)
        bad += bool(run.failures)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
