# SPDX-License-Identifier: AGPL-3.0-only
"""Read the answer sets used by Circuit's comparison tests, without running a server."""
from collections import Counter, defaultdict
from hashlib import sha256
from pathlib import Path
import json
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
    bodies = {}
    counts = Counter()
    by_creature = defaultdict(Counter)
    gaps = []
    for line in (root / path).read_text().splitlines():
        if line.startswith("body "):
            name, kind = line.split()[1:3]
            bodies[name] = kind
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
            outcome = "unstable"
        elif "open:" + release in flags:
            gaps.append(" ".join(fields[:index]))
            outcome = "different"
        else:
            outcome = "matched"
        counts[outcome] += 1
        walker = bodies[fields[2].partition("@")[0]]
        by_creature[walker][outcome] += 1
    if not counts["matched"]:
        raise ValueError(f"{path}: no comparisons for {release}")
    return dict(counts), dict(by_creature), gaps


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
    """The full tree comparison checks every root, in order, at every level."""
    commands = root / "tests/fixtures/commands"
    recorded = [line.split()[1] for line in (commands / f"tree-{release}.txt").read_text().splitlines()
                if line.startswith("4 ")]
    table = (root / f"src/view/command_tree_{release.replace('.', '_')}.inc").read_text()
    rows = section(table, r'R"tree\(\n(.*?)\)tree"', "command nodes").splitlines()
    count = int(section(rows[0], r' 1-(\d+)$', "command roots"))
    declared = [line.split()[1] for line in rows[1:count+1]]
    if declared != recorded or len(set(declared)) != count:
        raise ValueError(f"{release}: command table and recorded roots disagree")
    tests = (root / "tests/view/command_level_cases.cpp").read_text()
    if "absent.contains" in tests or "partial.contains" in tests:
        raise ValueError(f"{release}: command comparison excludes recorded paths")
    return sorted(declared), []


def suggestions(root, release):
    text = (root / "tests/view/suggestion_cases.cpp").read_text()
    if "any_of(open" in text or "expected.entries.erase" in text:
        raise ValueError("suggestion comparison excludes recorded answers")
    requests = [line for line in (root / f"tests/fixtures/commands/suggestions-{release}.txt").read_text().splitlines()
                if line.startswith(("?", "%"))]
    if not requests:
        raise ValueError(f"{release}: no suggestion comparisons")
    return dict(compared=len(requests), skipped=0), []


def exchanges(root, release):
    """Only the files replayed by exchange::replay use '-' to mean a mismatch."""
    tests = (root / "tests/view/world_operation_cases.cpp").read_text()
    names = {f"{name}-{release}" for name in re.findall(r'\bboth\("([\w-]+)"', tests)}
    names.update(name for name in re.findall(r'replay\(server, "([\w.-]+)"\)', tests) if name.endswith("-" + release))
    talks = (root / "tests/view/recorded_talk_cases.cpp").read_text()
    names.update(f"{name}-{release}" for name in re.findall(r'\btalk\("([\w-]+)"', talks))
    directory = root / "tests/fixtures/commands"
    names.update(name for name in re.findall(r'\bpack_talk\("([\w.-]+)"', talks) if name.endswith("-" + release))
    others = {"echo", "tree", "suggestions", "schedule-level"}
    files = {p.stem for p in directory.glob(f"*-{release}.txt") if p.stem.removesuffix("-" + release) not in others}
    if not names or names != files:
        raise ValueError(f"{release}: command replays and files differ: {sorted(names ^ files)}")

    # A separately checked store discrepancy has no '-' prefix in the recording.
    source = (root / "tests/view/command_exchange.hpp").read_text()
    # The two C++ lists contain quoted command strings, including escaped SNBT.
    exact = {}
    for topic, label in (("life", "witch_replies"), ("irep", "loot_replies")):
        commands = section(source, label + r'\[\]\{(.*?)\};', topic + " replies now compared")
        exact[f"{topic}-{release}"] = set(json.loads("[" + commands + "]"))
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
            if not line or line[0] in "#<=.!$":  # "$" writes a file of a pack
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
            compared = line.startswith("- ") and command in exact.get(name, ())
            if line.startswith(("-", "%-")) and not compared:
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


def exact_drop(mode, tool):
    # The fixture labels the whole table. Shears select a branch which
    # content_tests additionally runs with no source of random numbers.
    return mode == "deterministic" or (mode == "random" and tool.removeprefix("minecraft:") == "shears")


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
        if mode not in ("random", "deterministic"):
            raise ValueError(f"{release}: unknown drop comparison {mode}")
        if not exact_drop(mode, tool):
            limited.append(f"{block} {tool} {enchantment}")
        elif mode == "random" and f'if (f[2] == "{tool}") require(roll(nullptr) == f[4]' not in text:
            raise ValueError(f"{release}: missing comparison without a draw for {block} {tool}")
        counts[mode] += 1
    expected = re.search(r'require\(exact == (\d+) && random == (\d+)', text)
    if not expected or tuple(map(int, expected.groups())) != (counts["deterministic"], counts["random"]):
        raise ValueError(f"{release}: drop recordings and content test disagree")
    return dict(tables=blocks, used=used, deterministic=sum(counts.values()) - len(limited), reachable=len(limited)), limited


def admission(root, protocol):
    text = (root / "tests/view/client_data_cases.cpp").read_text()
    if "if (kept != o.kept)" not in text:
        raise ValueError("creative slot comparison must check every decision")
    count = 0
    for line in (root / f"tests/fixtures/component_admission/{protocol}.tsv").read_text().splitlines():
        if not line or line.startswith("#"):
            continue
        outcome, component, name, value = line.split("\t")
        if outcome not in ("kept", "refused"):
            raise ValueError(f"{protocol}: unknown creative slot outcome for {component} {name}")
        count += 1
    if not count:
        raise ValueError(f"{protocol}: no creative slot comparisons")
    return dict(checked=count, allowed=0), []


def collect(root, manifest):
    release = manifest["release"]
    root = Path(root)
    gaps = {}
    ways, walkers, gaps["navigation"] = navigation(root, release)
    halls = villages(root)
    gaps["villages"] = [f"{group}: {answer}" for group, answers in halls.items() for answer in answers]
    commands, roots, gaps["commands"], gaps["stores"], blocks = exchanges(root, release)
    declared, gaps["declarations"] = command_tree(root, release)
    offers, gaps["suggestions"] = suggestions(root, release)
    drops, gaps["random_drops"] = loot(root, release)
    components, gaps["admission"] = admission(root, manifest["protocol"])
    registry = (root / f"tests/fixtures/registries/java-{release}.txt").read_text()
    rules = section(registry, r'\ngame_rules ([^\n]+)', "game rules").split()
    source = (root / "src/contracts/version.cpp").read_text()
    values = section(source, "game_rules_" + release.replace(".", "_") + r'\{(.*?)\n\};', "rule table")
    active = re.findall(r'GameRule\{"(\w+)", [^}]*, false\}', values)
    if sorted(active) != sorted(rules) or len(set(rules)) != len(rules):
        raise ValueError(f"{release}: non-experimental game rules differ from the recording")
    open_dir = root / manifest["circuit_schemas"]["open_traces"]
    gaps["traces"] = [line for line in (open_dir / "EXPECTED.txt").read_text().splitlines()
                      if line and not line.startswith("#")]
    if sorted(row.split()[0] for row in gaps["traces"]) != sorted(path.name for path in open_dir.glob("*.ctrace")):
        raise ValueError(f"{release}: open traces and EXPECTED.txt differ")
    growth = (root / "tests/content/growth_trace_cases.cpp").read_text()
    gaps["acacia"] = []
    if 'if (open_acacia(cells, extra, engine))' in growth:
        cells = section(growth, r'bool open_acacia.*?\bopen\{(.*?)\};', "extra acacia leaves")
        gaps["acacia"] = re.findall(r'\{\{[0-9, ]+\}, \d+\}', cells)
    return dict(navigation=ways, walkers=walkers, villages=halls, commands=commands, roots=roots, declared=declared,
                suggestions=offers, block_drops=drops, block_loot=blocks, admission=components, rules=rules, gaps=gaps)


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


def comparisons(bundle, manifest, results):
    """Each group has its own release and scope. A difference wins over passing examples."""
    release = manifest["release"]
    commands = "tests/fixtures/commands/"
    gaps = results["gaps"]

    def case(key, scope, location, description, counts, different=False):
        return scope, dict(id=f"recording/{key}/{release}", versions=[bundle], kind="black_box",
                           status="failing" if different else "passing", location=location,
                           description=description, results=counts)

    yield case("navigation", ["V26.navigation"], "tests/fixtures/behavior/navigation.txt",
               "Stable navigation answers by creature and course", results["navigation"], gaps["navigation"])
    for name, counts in results["walkers"].items():
        if counts["matched"] or counts["different"]:
            yield case("navigation/" + name, ["entity/minecraft:" + name], "tests/fixtures/behavior/navigation.txt",
                       f"Navigation trials with {name} as the walker", counts, counts["different"])
    for title, names in results["villages"].items():
        group = title.split()[1].rstrip(",")
        target = {"claim": "poi", "lose": "poi", "restock": "trading"}.get(group, "villagers")
        yield case("villages/" + group, ["V28." + target, "entity/minecraft:villager"], "tests/view/settlement_cases.cpp",
                   title, dict(different=len(names), answers=names), names)
    yield case("admission", ["V03.item_components"], f"tests/fixtures/component_admission/{manifest['protocol']}.tsv",
               "Creative slot decisions for recorded component values", results["admission"])
    yield case("exchanges", ["V31.grammar"], commands, "Command replies and stored results",
               results["commands"], gaps["commands"] or gaps["stores"])
    yield case("suggestions", ["V31.grammar"], commands + f"suggestions-{release}.txt",
               "Command suggestions, replacement ranges and tooltips", results["suggestions"], gaps["suggestions"])
    yield case("tree", ["V31.grammar", "V31.selectors_and_permissions"], commands + f"tree-{release}.txt",
               "Command declarations by permission level", dict(roots=len(results["declared"]),
               omitted=gaps["declarations"]), gaps["declarations"])
    yield case("block_loot", ["V25.loot"], commands, "Command exchanges using block loot tables",
               dict(different=len(results["block_loot"]), exchanges=results["block_loot"]), results["block_loot"])
    # Do not count refused nonsense or version-specific unknown commands as implementations.
    mechanics = {"team": "V31.scoreboard_and_teams", "scoreboard": "V31.scoreboard_and_teams",
                 "ride": "V21.riding", "function": "V30.functions", "schedule": "V30.functions",
                 "advancement": "V30.advancements", "gamerule": "V31.gamerules"}
    for name in results["declared"]:
        counts = results["roots"].get(name, {})
        omitted = [p for p in gaps["declarations"] if p.split()[0] == name]
        scope = ["command/minecraft:" + name]
        if name in mechanics and counts:
            scope.append(mechanics[name])
        yield case("command/" + name, scope, commands, f"/{name} declaration and recorded exchanges",
                   dict(counts, omitted=omitted), omitted or counts.get("different") or counts.get("store_difference"))
