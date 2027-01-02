#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Checks that the rule sets before v15 still behave as they were released.

Worlds and logs made under an older rule set go on under it, byte for byte.
Two programs are built from tests/older/play.cpp, one inside a copy of the
released source and one here. Both play the same random worlds; every input,
state, trace and refusal must be the same, and the states that the released
program saves must open here. The oracle of this source plays them, too.

  older_rules.py prepare DIR            a copy of the released source with the
                                        player; build its target older_play there
  older_rules.py compare OLD NEW DIR    play and compare; exit 1 if anything
                                        differs
"""
import argparse
import collections
import pathlib
import re
import shutil
import subprocess
import sys

RELEASED = "681aa646"
ROOT = pathlib.Path(__file__).resolve().parent.parent
LINE = re.compile(r"(\d+) input (\w+) state (\w+) trace (\w+) refused ([^|]*)\|(.*)")


def prepare(args):
    target = pathlib.Path(args.folder).resolve()
    if not target.exists():
        subprocess.run(["git", "-C", str(ROOT), "worktree", "add", "--detach", str(target), args.commit], check=True)
    shutil.copytree(ROOT / "tests/older", target / "tests/older", dirs_exist_ok=True)
    build = target / "xmake.lua"
    line = 'includes("tests/older")'
    if line not in build.read_text():
        build.write_text(build.read_text() + f"\n{line}\n")
    print(f"{target}: now build the target older_play there, in the same mode as here")


def play(program, folder, args, *more):
    return subprocess.Popen([program, "play", str(folder), str(args.first), str(args.worlds), "--ticks", str(args.ticks), "--scene", str(args.scene),
                             "--jobs", str(max(1, args.jobs)), *more])


def read(folder, world):
    path = folder / f"{world}.log"
    return path.read_text(errors="replace").splitlines() if path.exists() else ["no log"]


def first_difference(old, new):
    """The first line that differs, without the lines that only count."""
    old, new = ([line for line in lines if not line.startswith("cover ")] for lines in (old, new))
    for i in range(max(len(old), len(new))):
        a, b = (lines[i] if i < len(lines) else "nothing" for lines in (old, new))
        if a != b:
            # The released program stops where it cannot open its own save.
            return None if a.startswith("threw ") else (a, b)
    return None


def parts(a, b):
    x, y = LINE.match(a), LINE.match(b)
    if not x or not y:
        return None, f"{a[:200]} / {b[:200]}"
    names = ["tick", "input", "state", "trace", "refusals", "commands"]
    return int(x[1]), ", ".join(n for n, p, q in zip(names, x.groups(), y.groups()) if p != q)


def explain(args, world, tick, folders, engine):
    """Plays a world again up to the tick and prints what differs there."""
    found = []
    place = pathlib.Path(args.folder) / "explain"
    shutil.rmtree(place, ignore_errors=True)
    for side, program, more in (("old", args.old, []), ("new", args.new, ["--engine", engine])):
        folder = place / side
        folder.mkdir(parents=True)
        for save in folders[0].glob(f"{world}.*.save"):
            shutil.copy(save, folder)
        subprocess.run([program, "play", str(folder), str(world), "1", "--ticks", str(args.ticks), "--scene", str(args.scene), "--jobs", "1", "--saves", "read",
                        "--state", str(tick), str(place / f"{side}.state"), "--trace", str(tick), *more], check=False)
        log = read(folder, world)
        found.append([line for line in log if line.startswith("  ")])
        last = next((i for i, line in enumerate(log) if line.startswith(f"{tick} input")), 0)
        context = [line for line in log[max(0, last - 8):last + 1] if not line.startswith("  ")]
    for line in context:
        m = LINE.match(line)
        print("     ", f"{m[1]}:{m[6]}"[:300] if m else line[:200])
    for a, b in zip(found[0] + ["nothing"] * 400, found[1] + ["nothing"] * 400):
        if a != b:
            print(f"      trace was {a.strip()}\n      trace is  {b.strip()}")
            break
    done = subprocess.run([args.new, "differ", str(place / "old.state"), str(place / "new.state")], check=False, capture_output=True, text=True)
    print("     ", (done.stdout + done.stderr).strip().replace("\n", "\n      ")[:args.width])


def compare(args):
    base = pathlib.Path(args.folder)
    runs = [("old", args.old, ["--saves", "write"]), ("new", args.new, ["--saves", "read"]),
            ("oracle", args.new, ["--saves", "read", "--engine", "oracle"])]
    if args.engine != "both":
        runs = [r for r in runs if r[0] in ("old", "new" if args.engine == "strict" else "oracle")]
    folders = []
    for name, program, more in runs:
        folder = base / name
        if not (args.keep_old and name == "old" and folder.exists()):
            shutil.rmtree(folder, ignore_errors=True)
            folder.mkdir(parents=True)
            if name != "old":
                for save in folders[0].glob("*.save"):
                    (folder / save.name).symlink_to(save.resolve())
            if play(program, folder, args, *more).wait():
                sys.exit(f"{program} failed")
        folders.append(folder)
    seen, ticks, unfinished, different = collections.Counter(), 0, [], []
    for world in range(args.first, args.first + args.worlds):
        logs = [read(f, world) for f in folders]
        for line in logs[0]:
            if line.startswith("cover "):
                name, count = line[6:].rsplit(" ", 1)
                seen[name] += int(count)
            ticks += " input " in line
        if logs[0][-1] != "end":
            unfinished.append((world, logs[0][-1][:300]))
        for (name, _, _), log in zip(runs[1:], logs[1:]):
            found = first_difference(logs[0], log)
            if found:
                different.append((world, name, logs[0][0], *found))
    print(f"{args.worlds} worlds, {ticks} ticks, {len(different)} differences, {len(unfinished)} worlds that the released program did not finish")
    for world, why in unfinished[:args.show]:
        print(f"  world {world} ended in the released program: {why}")
    for n, (world, engine, title, a, b) in enumerate(different):
        tick, what = parts(a, b)
        if n < args.list:
            print(f"  {title} [{engine}] tick {tick}: {what}")
        if n < args.show and tick is not None:
            explain(args, world, tick, folders, "strict" if engine == "new" else engine)
    groups = collections.defaultdict(list)
    for name, count in seen.items():
        kind, _, rest = name.partition(" ")
        groups[kind].append((count, rest))
    for kind in ("command", "refused", "unsupported", "entity", "save"):
        print(f"{kind}: " + ", ".join(f"{name} {count}" for count, name in sorted(groups[kind], reverse=True)))
    print(f"blocks: {len(groups['block'])} kinds; trace: {len(groups['trace'])} kinds")
    if args.blocks:
        print("blocks: " + ", ".join(sorted(name.removeprefix("minecraft:") for _, name in groups["block"])))
    return 1 if different else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(required=True)
    p = commands.add_parser("prepare")
    p.add_argument("folder")
    p.add_argument("--commit", default=RELEASED)
    p.set_defaults(run=prepare)
    c = commands.add_parser("compare")
    c.add_argument("old"), c.add_argument("new"), c.add_argument("folder")
    c.add_argument("--first", type=int, default=0)
    c.add_argument("--worlds", type=int, default=512)
    c.add_argument("--ticks", type=int, default=100)
    c.add_argument("--scene", type=int, default=-1, help="one scene in every world, by its number in world.hpp")
    c.add_argument("--jobs", type=int, default=8)
    c.add_argument("--engine", choices=["both", "strict", "oracle"], default="both")
    c.add_argument("--keep-old", action="store_true", help="use the results of the released program that are there")
    c.add_argument("--list", type=int, default=40, help="differences to name")
    c.add_argument("--show", type=int, default=8, help="differences to explain")
    c.add_argument("--width", type=int, default=1500, help="characters of an explanation")
    c.add_argument("--blocks", action="store_true", help="name the blocks that the worlds held")
    c.set_defaults(run=compare)
    args = parser.parse_args()
    return args.run(args)


if __name__ == "__main__":
    sys.exit(main())
