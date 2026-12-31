# SPDX-License-Identifier: AGPL-3.0-only
"""Read the answer sets used by Circuit's comparison tests, without running a server."""
from collections import Counter, defaultdict
from hashlib import sha256
from pathlib import Path
import re


def strings(text):
    return re.findall(r'"([^"]*)"', re.sub(r'//.*', '', text))


def section(source, pattern, label):
    found = re.search(pattern, source, re.S)
    if not found:
        raise ValueError(f"cannot read {label}")
    return found[1]


def navigation(root, release):
    """behavior_cases.cpp selects one answer column, ignoring unstable trials."""
    tests = (root / "tests/view/behavior_cases.cpp").read_text()
    topics = set(re.findall(r'compare\("java-' + re.escape(release) + r'", "([^"]+)"\)', tests))
    path = "tests/fixtures/behavior/navigation.txt"
    counts = Counter()
    gaps = []
    for line in (root / path).read_text().splitlines():
        if not line.startswith("try "):
            continue
        fields = line.split()
        index = 7 if fields[4] in ("reach", "route") else 6
        answers = fields[index:index+2]
        flags = fields[index+2:]
        if (not any(fields[1].startswith(topic) for topic in topics) or len(answers) != 2 or
                not set(answers) <= {"yes", "no", "ring", "direct", "?"} or
                not set(flags) <= {"open:1.21.4", "open:1.21.8"} or len(set(flags)) != len(flags)):
            raise ValueError(f"{path}: unrecognized or untested trial {line}")
        if answers[release == "1.21.8"] == "?":
            if "open:" + release in flags:
                raise ValueError(f"{path}: unstable trial marked open: {line}")
            counts["unstable"] += 1
        elif "open:" + release in flags:
            gaps.append(" ".join(fields[:index]))
        else:
            counts["matched"] += 1
    if not counts["matched"]:
        raise ValueError(f"{path}: no comparisons for {release}")
    return dict(counts, different=len(gaps)), gaps


def villages(root):
    """One comparison group per Answers instance, not per call site inside a loop."""
    text = (root / "tests/view/settlement_cases.cpp").read_text()
    groups = {}
    for test in text.split('CIRCUIT_TEST("')[1:]:
        name = test.partition('"')[0]
        names = strings(section(test, r'Answers\s+\w+\(\{(.*?)\}\);', name))
        if name in groups or len(set(names)) != len(names):
            raise ValueError(f"duplicate village group or answer in {name}")
        groups[name] = names
    if not groups:
        raise ValueError("no village comparisons")
    return groups


def command_tree(root, release):
    """Match the declaration test's exclusions against the actual pruned tree."""
    commands = root / "tests/fixtures/commands"
    recorded = {line.split()[1] for line in (commands / f"tree-{release}.txt").read_text().splitlines()
                if line and not line.startswith("#")}
    table = (root / "src/view/command_table.cpp").read_text()
    omitted = strings(section(table, r'\bmissing\[\]\s*\{(.*?)\};', "pruned command paths"))
    tests = (root / "tests/view/command_level_cases.cpp").read_text()
    for label in ("absent", "partial"):
        expected = set(strings(section(tests, label + r'\{(.*?)\}', label + " command roots")))
        actual = {name.split()[0] for name in omitted if (" " in name) == (label == "partial")}
        if expected != actual:
            raise ValueError(f"{release}: command table and tests disagree on {label} roots")
    return sorted(recorded.difference(omitted)), sorted(p for p in omitted if p.split()[0] in recorded)


def suggestions(root, release):
    text = (root / "tests/view/suggestion_cases.cpp").read_text()
    prefixes = tuple(strings(section(text, r'\bopen\[\]\s*\{(.*?)\};', "open suggestions")))
    requests = [line for line in (root / f"tests/fixtures/commands/suggestions-{release}.txt").read_text().splitlines()
                if line.startswith(("?", "%"))]
    skipped = [q for q in requests if q.partition(" ")[2].startswith(prefixes)]
    return dict(compared=len(requests) - len(skipped), skipped=len(skipped)), skipped


def exchanges(root, release):
    """Only the files replayed by exchange::replay use '-' to mean a mismatch."""
    tests = (root / "tests/view/world_operation_cases.cpp").read_text()
    names = {f"{name}-{release}" for name in re.findall(r'\bboth\("([\w-]+)"', tests)}
    names.update(name for name in re.findall(r'replay\(server, "([\w.-]+)"\)', tests) if name.endswith("-" + release))
    directory = root / "tests/fixtures/commands"
    others = {"echo", "tree", "suggestions", "schedule-level"}
    files = {p.stem for p in directory.glob(f"*-{release}.txt") if p.stem.removesuffix("-" + release) not in others}
    if not names or names != files:
        raise ValueError(f"{release}: command replays and files differ: {sorted(names ^ files)}")

    # A separately checked store discrepancy has no '-' prefix in the recording.
    source = (root / "tests/view/command_exchange.hpp").read_text()
    exception = re.search(r'bool open_roll = (.*?);\s*if \(gap \|\| open_roll\)', source, re.S)
    extra = None
    if exception and f'"clone2-{release}"' in exception[1]:
        extra = (f"clone2-{release}", int(section(exception[1], r'ordinal == (\d+)', "open roll number")),
                 section(exception[1], r'text == "([^"]+)"', "open roll text"))

    counts, roots = Counter(), defaultdict(Counter)
    marked, stores, block_loot = [], [], []
    for name in sorted(names):
        ordinal = 0
        lines = (directory / (name + ".txt")).read_text().splitlines()
        for number, line in enumerate(lines, 1):
            if not line or line[0] in "#<=.!":
                continue
            if line[0] in "->~*@^":
                ordinal += 1
            elif line[0] != "%":
                raise ValueError(f"{name}:{number}: unknown command marker")
            if line[0] == "~":
                counts["uncompared"] += 1
                continue
            command = line[2:].partition(" ")[2] if line[0] == "%" else line[2:]
            key = command.split()[0].removeprefix("minecraft:")
            if line.startswith(("-", "%-")):
                marked.append(f"{name}:{number} {line}")
                if key == "loot" and "minecraft:blocks/" in command:
                    block_loot.append(marked[-1])
                outcome = "different"
            elif (name, ordinal, command) == extra and lines[number] == "= -":
                stores.append(f"{name}:{number} {line}")
                outcome = "store_difference"
            else:
                outcome = "masked" if line[0] in "*@^" else "matched"
            counts[outcome] += 1
            roots[key][outcome] += 1
    return dict(counts), {k: dict(v) for k, v in roots.items()}, marked, stores, block_loot


def loot(root, release):
    text = (root / "tests/content/content_tests.cpp").read_text()
    row = section(text, r'Expected\{"\w+", "java-' + re.escape(release) + r'", "[\d.]+", ([\d, ]+)\}', "block loot totals")
    blocks, used, recipes, crafted = map(int, row.split(","))
    counts = Counter()
    limited = []
    for line in (root / "tests/fixtures/loot/block-drops.tsv").read_text().splitlines():
        if not line.startswith(release + "\t"):
            continue
        version, block, tool, enchantment, drops, mode = line.split("\t")
        if mode == "random":
            limited.append(f"{block} {tool} {enchantment}")
        elif mode != "deterministic":
            raise ValueError(f"{release}: unknown drop comparison {mode}")
        counts[mode] += 1
    expected = re.search(r'require\(exact == (\d+) && random == (\d+)', text)
    if not expected or tuple(map(int, expected.groups())) != (counts["deterministic"], counts["random"]):
        raise ValueError(f"{release}: drop recordings and content test disagree")
    return dict(tables=blocks, used=used, deterministic=counts["deterministic"], reachable=len(limited)), limited


def collect(root, manifest):
    release = manifest["release"]
    root = Path(root)
    gaps = {}
    ways, gaps["navigation"] = navigation(root, release)
    halls = villages(root)
    gaps["villages"] = [f"{group}: {answer}" for group, answers in halls.items() for answer in answers]
    commands, roots, gaps["commands"], gaps["stores"], blocks = exchanges(root, release)
    declared, gaps["declarations"] = command_tree(root, release)
    offers, gaps["suggestions"] = suggestions(root, release)
    drops, gaps["random_drops"] = loot(root, release)
    open_dir = root / manifest["circuit_schemas"]["open_traces"]
    gaps["traces"] = [line for line in (open_dir / "EXPECTED.txt").read_text().splitlines()
                      if line and not line.startswith("#")]
    if sorted(row.split()[0] for row in gaps["traces"]) != sorted(path.name for path in open_dir.glob("*.ctrace")):
        raise ValueError(f"{release}: open traces and EXPECTED.txt differ")
    growth = (root / "tests/content/growth_trace_cases.cpp").read_text()
    if 'if (open_acacia(cells, extra, engine))' in growth:
        cells = section(growth, r'bool open_acacia.*?\bopen\{(.*?)\};', "extra acacia leaves")
        gaps["acacia"] = re.findall(r'\{\{[0-9, ]+\}, \d+\}', cells)
    return dict(navigation=ways, villages=halls, commands=commands, roots=roots, declared=declared,
                suggestions=offers, block_drops=drops, block_loot=blocks, gaps=gaps)


def review(gaps):
    """Pin identities too. Closing one gap while opening another changes the review."""
    return {name: dict(count=len(lines), sha256=sha256("\n".join(sorted(lines)).encode()).hexdigest())
            for name, lines in gaps.items() if lines}


def reviews(inputs):
    result = {}
    for bundle, recordings in inputs["recordings"].items():
        cases = [case["id"] for case in inputs["cases"]["cases"]
                 if bundle in case["versions"] and case["status"] in ("failing", "unsupported")]
        result[bundle] = review(dict(recordings["gaps"], cases=cases))
    return result
