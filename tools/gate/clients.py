#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Run and audit protocol probes, game clients and captured play streams."""
import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import tempfile

import scenarios

VERSIONS = ("1.21.4", "1.21.8")
LOCK = Path(__file__).with_name("clients.txt")
RESTART = {
    "reopen": (10, "a6082718c18aa2ea6412c6805924445844b5cee684c4b29d4fce7850f215dbb1"),
    "location": (4, "4ca4b1f0c1f406bf4b3c1cd5bfd05a7738673a4a1a664ae70bf5af9ac5468c71"),
}
SHA = re.compile("[0-9a-f]{64}")


def check(ok, message):
    if not ok:
        raise ValueError(message)


@dataclass(frozen=True, order=True)
class Case:
    suite: str
    version: str
    steps: int
    source: str
    expected: str


def inventory(path):
    cases = {}
    for line in path.read_text().splitlines():
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        suite, version, steps, source, expected = line.split()
        check(re.fullmatch("(protocol|client|replay)/[a-z0-9-]+", suite), suite)
        check(version in VERSIONS and (suite, version) not in cases, line)
        check(SHA.fullmatch(source) and (SHA.fullmatch(expected) or
              (expected == "-" and suite.startswith("client/") and not suite.startswith("client/light-"))), line)
        check(int(steps) > 0, line)
        cases[suite, version] = Case(suite, version, int(steps), source, expected)
    for suite in {c.suite for c in cases.values()}:
        actual = {v for name, v in cases if name == suite}
        check(actual == set(VERSIONS), suite)
    groups = Counter(suite.split("/")[0] for suite, v in cases)
    check(groups == {"client": 14, "protocol": 150, "replay": 6}, "incomplete client inventory")
    return sorted(cases.values())


def fingerprint(entry, probes, references):
    probe = scenarios.inside(probes, entry.probe)
    pack = scenarios.pack_of(entry, probes, references)
    files = [(p.relative_to(pack).as_posix(), scenarios.sha256_of(p))
             for p in sorted(pack.rglob("*")) if p.is_file()] if pack else []
    data = [scenarios.sha256_of(probe), entry.compare, entry.args, entry.env, entry.exit, files]
    return hashlib.sha256(json.dumps(data, sort_keys=True).encode()).hexdigest()


def require_env(key):
    value = os.environ.get(key)
    check(value, f"missing {key}")
    return value


def check_inputs(cases):
    manifest = scenarios.load_manifest(require_env("CIRCUIT_SCENARIO_MANIFEST"), VERSIONS)
    probes = Path(require_env("CIRCUIT_PROBE_DIR")).resolve()
    references = Path(require_env("CIRCUIT_REFERENCE_DIR")).resolve()
    expected = {(c.suite.split("/")[1], c.version): c for c in cases if c.suite.startswith("protocol/")}
    check(set(manifest) == set(expected), "missing or unexpected protocol scenarios")
    for key, entry in manifest.items():
        check(entry.applicable and entry.sha256 == expected[key].expected, f"wrong reference for {key}")
        scenarios.check_reference(entry, references)
        check(fingerprint(entry, probes, references) == expected[key].source, f"probe or pack changed for {key}")
    return manifest


def verify_report(path, count, digest, version=None):
    script = path.with_suffix(".txt")
    check(scenarios.sha256_of(script) == digest, f"incorrect script for {path}")
    steps = [s.split("#", 1)[0].strip() for s in script.read_text().splitlines()]
    steps = [s for s in steps if s]
    lines = path.read_text().splitlines()
    check(len(steps) == count and lines and lines[-1] == "done" and
          lines[0].endswith(f" steps {count}"), f"incomplete client report {path}")
    if version:
        versions = re.findall(r"(?<!\d)1\.21\.\d+", lines[0])
        check(all(v == version for v in versions), f"wrong client version in {path}")
    samples = []
    records = iter(lines[1:-1])
    for i, step in enumerate(steps):
        expected = f"OK [{i}] {step}"
        if step.startswith("log_light "):
            observed = next(records, "")
            check(observed.startswith(expected + " :: "), f"missing light reading {i} in {path}")
            samples.append(observed.split("] ", 1)[1] + "\n")
        check(next(records, "").partition(" :: ")[0] == expected, f"incorrect step {i} in {path}")
    check(next(records, None) is None, f"extra records in {path}")
    if samples or path.stem.startswith("light-"):
        check(len(samples) == 14 and "".join(samples).encode() == (path.parent / "samples.txt").read_bytes(),
              "inconsistent light samples")


def verify_launch(folder, version):
    # A script can be byte-identical on the two releases. Its path and
    # the requested version in result.json do not identify the process.
    client = (folder / "client.log").read_text(errors="replace")
    launches = re.findall(r"\bLoading Minecraft (\S+) with Fabric Loader\b", client)
    check(launches == [version], f"wrong client launch in {folder}")
    return verify_server(folder, version)


def verify_server(folder, version):
    server = (folder / "server.log").read_text()
    check(not scenarios.fault_line(server), f"the server reported a fault in {folder}: {scenarios.fault_line(server)}")
    serving = re.findall(r"^Serving java-([\d.]+) strict offline at 127\.0\.0\.1:\d+ tick (\d+)$", server, re.M)
    stopped = re.findall(r"^Stopped at tick (\d+)$", server, re.M)
    check(len(serving) == len(stopped) == 1 and serving[0][0] == version, f"wrong server history in {folder}")
    start, stop = int(serving[0][1]), int(stopped[0])
    check(stop > start, f"server did not advance in {folder}")
    return start, stop


def verify_restarts(root, data, version):
    ticks = data["ticks"]
    check(len(ticks) == 3 and all(type(t) is int and t > 0 for t in ticks)
          and ticks == sorted(set(ticks)), "invalid smoke restart ticks")
    start = 0
    for stage, stop in zip(("build", "reopen", "location"), ticks):
        check(verify_launch(root / stage, version) == (start, stop), f"wrong {stage} restart history")
        start = stop

    world = root / "world"
    lines = (world / "manifest").read_text().splitlines()
    check(data["manifest"] == "circuit-world 2" and lines[:3] ==
          [data["manifest"], f"bundle java-{version}", "rules circuit-reference-rules-v14"], "incorrect smoke world")
    check(len(data["generations"]) == 2, "missing retained generation")
    serial = None
    for kind, record, line in zip(("checkpoint", "previous"), data["generations"], lines[3:5], strict=True):
        label, tick, number, digest, columns = record
        check(label == kind and type(tick) is int and (tick == ticks[-1] if serial is None else 0 <= tick <= ticks[-1])
              and type(number) is int and number > 0 and (serial is None or number < serial)
              and type(columns) is int and columns > 0 and SHA.fullmatch(digest), f"bad {kind} generation")
        filename = f"gen-{tick:020d}-{number:010d}.bin"
        check(line == f"{kind} {filename} {digest}" and scenarios.sha256_of(world / filename) == digest,
              f"wrong {kind} generation")
        serial = number


def verify_case(case, out, manifest):
    group, name = case.suite.split("/")
    data = json.loads((out / "result.json").read_text())
    check((data["version"], data["suite"], data["steps"], data["result"]) ==
          (case.version, name, case.steps, "PASS"), f"missing or incorrect result for {case.suite} {case.version}")
    if group == "client":
        verify_report(out / (name + ".report"), case.steps, case.source, case.version)
        if name == "smoke":
            for step in ("reopen", "location"):
                count, digest = RESTART[step]
                verify_report(out / (step + ".report"), count, digest, case.version)
            verify_restarts(out / name / case.version, data, case.version)
        elif name.startswith("light-") or name == "showcase":
            start, stop = verify_launch(out, case.version)
            check((start, stop) == (data["start"], data["stop"]), f"wrong {name} ticks")
            if name == "light-build":
                check(start == 0, "lighting requires a fresh world")
            elif name == "light-check":
                build = out.parent / f"client-light-build-{case.version}"
                check(start == verify_launch(build, case.version)[1], "wrong lighting restart")
        else:
            start, _ = verify_launch(out / name / case.version / "build", case.version)
            check(start == 0, f"expected a fresh {name} world")
        if name.startswith("light-"):
            check(data["samples"] == 14 and
                  scenarios.sha256_of(out / "samples.txt") == data["sha256"] == case.expected,
                  "light observations differ")
    elif group == "replay":
        check(data["script"] == case.source, "different replay input")
        if name == "craft":
            # Both versions share the same 48 observations.
            check(verify_server(out, case.version)[0] == 0, "craft replay requires a fresh world")
            raw = out / "actual.out"
            check(len(raw.read_bytes().splitlines()) == case.steps, "wrong step count")
        else:
            raw = out / "actual"
            check(data["events"] == 31 and data["frames"] == len(raw.read_bytes().splitlines()),
                  "missing play events or frames")
        check(scenarios.sha256_of(raw) == case.expected == data["sha256"], "different replay output")
    else:
        path = out / f"{name}-{case.version}.out"
        check(path.stat().st_size and scenarios.sha256_of(path) == data["sha256"], "protocol output changed")
        log = (out / f"{name}-{case.version}.server.log").read_text()
        check(not scenarios.fault_line(log), f"the server reported a fault: {scenarios.fault_line(log)}")
        serving = re.findall(r"^Serving java-([\d.]+) strict offline at 127\.0\.0\.1:\d+ tick (\d+)$", log, re.M)
        stopped = re.findall(r"^Stopped at tick (\d+)$", log, re.M)
        check(serving == [(case.version, "0")] and len(stopped) == 1 and int(stopped[0]) > 0,
              "incomplete protocol server history")
        entry = manifest[name, case.version]
        reference = scenarios.check_reference(entry, require_env("CIRCUIT_REFERENCE_DIR"))
        check(data["reference"] == case.expected and scenarios.same(entry, reference, path)[0],
              "reference or protocol output changed")
        config = out / "server.properties"
        check(config.is_file() and config.read_text() == protocol_properties(case.version, name),
              "protocol server configuration changed")
    return data


def dump(path, record):
    path.write_text(json.dumps(record, sort_keys=True, indent=2) + "\n")


def protocol_properties(version, name):
    jar = Path(require_env("CIRCUIT_VANILLA_JAR_" + version.replace(".", "_"))).resolve(strict=True)
    # player-data measures the default radius before switching it to zero.
    radius = 10 if name == "player-data" else 0
    config = (f"game-version=java-{version}\nvanilla-server-jar={jar}\n"
              f"allow-local-commands=true\nplayer-rules=true\ngame-mode=creative\ngame-rule.spawnRadius={radius}\n"
              "entity-namespace=05bfe2b5-9f84-461c-9b88-de5500006300\n")
    if name in {"drown", "window-sync"}:
        # Both probes open the surface at Y=-61. The drowning pit needs
        # walls and support for sand. After scooping the water, the bucket
        # ray in window-sync must hit the exposed dirt at Y=-62.
        settings = dict(biome="minecraft:plains", lakes=False, features=False, structure_overrides=[],
                        layers=[dict(block="minecraft:bedrock", height=1), dict(block="minecraft:dirt", height=2),
                                dict(block="minecraft:grass_block", height=1)])
        config += "level-type=minecraft:flat\ngenerator-settings=" + json.dumps(settings, separators=(",", ":")) + "\n"
    return config


def run_protocol(case, entry, server, folder, port):
    folder.mkdir()
    config = folder / "server.properties"
    config.write_text(protocol_properties(case.version, entry.scenario))
    args = argparse.Namespace(server=server, out=folder, cpus=None,
                              probes=require_env("CIRCUIT_PROBE_DIR"), references=require_env("CIRCUIT_REFERENCE_DIR"),
                              start_timeout=60, settle=2, probe_command=os.environ.get("CIRCUIT_PROBE_COMMAND", "node"))
    results = scenarios.Summary()
    scratch = os.environ.get("CIRCUIT_PROBE_WORKDIR") or None
    with tempfile.TemporaryDirectory(prefix="circuit-probe-", dir=scratch) as work:
        args.work = Path(work)
        scenarios.run_one(entry, args, {case.version: config}, port, results)
    check(len(results.lines) == 1 and results.lines[0][:2] == ("PASS", entry.step), str(results.lines))
    output = folder / f"{entry.scenario}-{case.version}.out"
    dump(folder / "result.json", dict(version=case.version, suite=entry.scenario, result="PASS",
                                    steps=1, reference=entry.sha256, sha256=scenarios.sha256_of(output)))


def run_adapter(case, tree, folder):
    group, name = case.suite.split("/")
    command = require_env("CIRCUIT_" + group.upper() + "_RUNNER")
    if name == "light-check":
        return  # The build and check clients must use the same restarted world.
    if name == "light-build":
        name = "lighting"
        folder = folder.parent / f"lighting-{case.version}"
    with folder.with_name(folder.name + ".log").open("wb") as log:
        proc = subprocess.Popen([command, tree, folder, case.version, name],
                                start_new_session=True, stdout=log, stderr=subprocess.STDOUT,
                                stdin=subprocess.DEVNULL)
        try:
            check(proc.wait(timeout=900) == 0, f"{case.suite} exited {proc.returncode}, see {log.name}")
        finally:
            if proc.poll() is None:
                os.killpg(proc.pid, signal.SIGKILL)
                proc.wait()
    if name == "lighting":
        for step in ("light-build", "light-check"):
            (folder / step).rename(folder.parent / f"client-{step}-{case.version}")


def audit(cases, root, server, manifest):
    outputs = {p.parent.name for p in root.glob("*/result.json")}
    expected = {key(c) for c in cases}
    check(outputs == expected, f"missing {sorted(expected-outputs)} or extra {sorted(outputs-expected)}")
    seen = []
    digest = (root / "server.sha256").read_text().strip()
    for case in cases:
        folder = root / key(case)
        if not case.suite.startswith("protocol/"):
            inputs = root / f"lighting-{case.version}" if case.suite.startswith("client/light-") else folder
            check((inputs / "inputs.sha256").read_text().split()[:1] == [digest], f"wrong server for {case.suite}")
        verify_case(case, folder, manifest)
        seen.append(dict(suite=case.suite, version=case.version, result=scenarios.sha256_of(folder / "result.json")))
    check(scenarios.sha256_of(server) == digest, "server changed")
    dump(root / "passed.json", seen)


def key(case):
    return case.suite.replace("/", "-") + "-" + case.version


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tree", type=Path, required=True)
    parser.add_argument("--mode", choices=("debug", "release"), default="debug")
    parser.add_argument("--out", type=Path, required=True, help="new results directory")
    parser.add_argument("--jobs", type=int, default=1, help="concurrent protocol clients")
    parser.add_argument("--port", type=int, default=25600)
    selection = parser.add_mutually_exclusive_group(required=True)
    selection.add_argument("--all", action="store_true")
    selection.add_argument("--case", action="append", dest="cases")
    args = parser.parse_args()
    tree = args.tree.resolve(strict=True)
    paths = list(tree.glob(f"build/*/*/{args.mode}/circuit-server"))
    check(len(paths) == 1, f"expected a single {args.mode} server under {tree}")
    server, = paths
    os.environ["CIRCUIT_CLIENT_MODE"] = args.mode
    check(os.access(server, os.X_OK), f"no executable {server}")
    available = inventory(LOCK)
    wanted = args.cases or []
    check(len(set(wanted)) == len(wanted), "duplicate selection")
    check(set(wanted) <= {c.suite for c in available}, "unknown client suite")
    chosen = [c for c in available if args.all or c.suite in wanted]
    check(chosen and 0 < args.jobs <= 32 and 0 < args.port < 65536 - len(chosen), "invalid selection or resource limits")
    if any(s.startswith("client/light-") for s in wanted):
        check({"client/light-build", "client/light-check"} <= set(wanted), "select both lighting scripts")
    protocols = [c for c in chosen if c.suite.startswith("protocol/")]
    manifest = check_inputs(available) if protocols else {}
    root = args.out.resolve()
    root.mkdir(parents=True, exist_ok=False)
    (root / "server.sha256").write_text(scenarios.sha256_of(server) + "\n")
    dump(root / "planned.json", [vars(c) for c in chosen])

    def run(pair):
        index, case = pair
        folder = root / key(case)
        try:
            if case.suite.startswith("protocol/"):
                entry = manifest[case.suite.split("/")[1], case.version]
                run_protocol(case, entry, server, folder, args.port + index)
            else:
                run_adapter(case, tree, folder)
            verify_case(case, folder, manifest)
            print("PASS", case.suite, case.version, flush=True)
            return True
        except Exception as error:
            print("FAIL", case.suite, case.version, error, flush=True)
            return False

    # Run the graphical clients serially and keep their timing independent
    # of the parallel protocol probes.
    results = [run((0, c)) for c in chosen if c not in protocols]
    with ThreadPoolExecutor(args.jobs) as pool:
        results.extend(pool.map(run, enumerate(protocols)))
    check(len(results) == len(chosen) and all(results), f"{results.count(False)} failed of {len(chosen)}")
    audit(chosen, root, server, check_inputs(available) if protocols else {})
    print(f"PASS {len(chosen)} executed client cases")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, scenarios.ManifestError) as error:
        sys.exit(f"FAIL clients: {error}")
