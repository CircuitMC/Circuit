#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Feature probes: one description per game version, one definition per probe, the same run everywhere.

  probe.py list     [selection]                      the probes and the versions they apply to
  probe.py run      [selection] --server official|circuit
  probe.py compare  [selection]                      Circuit with the official server, version by version
  probe.py compare  [selection] --between A B        the official servers of two versions
  probe.py table    [--format markdown|json]         the support table by ledger family and version
  probe.py versions                                  checks the version descriptions
  probe.py detect   --version V                      asks an official server what a description claims

A selection is any of: probe ids, --topic, --family, --version. Without one, everything is meant.
Exit status: 0 when nothing failed and nothing differs, 1 otherwise, 2 for a wrong command line.
See tools/probe/README.md.
"""
import argparse
import faulthandler
import gc
import json
import os
import shutil
import signal
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
from probekit import ProbeError, compare, detect, probes, recording, runner, table, versions   # noqa: E402

ROOT = Path(__file__).resolve().parents[2]


def parser():
    result = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = result.add_subparsers(dest="command", required=True)
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--version", action="append", default=[], help="a version with a description (repeatable)")
    common.add_argument("--recordings", default=os.environ.get("CIRCUIT_PROBE_RECORDINGS", ROOT / ".local/probe"),
                        help="where recordings are kept (CIRCUIT_PROBE_RECORDINGS; default .local/probe)")
    select = argparse.ArgumentParser(add_help=False)
    select.add_argument("probes", nargs="*")
    select.add_argument("--topic", action="append", default=[])
    select.add_argument("--family", action="append", default=[])
    machine = argparse.ArgumentParser(add_help=False)
    machine.add_argument("--jar", action="append", default=[], metavar="VERSION=PATH",
                         help="an official server jar; otherwise the variable named in the version's description")
    machine.add_argument("--work", default=os.environ.get("CIRCUIT_PROBE_WORK"),
                         help="scratch directory for worlds and unpacked libraries (CIRCUIT_PROBE_WORK)")
    machine.add_argument("--java", default="java")
    machine.add_argument("--memory", default="2G", help="heap of an official server")
    machine.add_argument("--port", type=int, help="fixed port instead of a free one")
    commands.add_parser("list", parents=[common, select])
    run = commands.add_parser("run", parents=[common, select, machine])
    run.add_argument("--server", choices=("official", "circuit"), required=True)
    run.add_argument("--circuit", help="the circuit-server binary; it is copied before the run")
    run.add_argument("--modules", default=os.environ.get("CIRCUIT_PROBE_NODE_MODULES"),
                     help="node_modules with minecraft-protocol, for probes with a client (CIRCUIT_PROBE_NODE_MODULES)")
    run.add_argument("--retries", type=int, default=2, help="further attempts of a failed run")
    run.add_argument("--turns", action="store_true",
                     help="let a frozen Circuit run the ticks it needs to take a client's input and to answer")
    run.add_argument("--keep", action="store_true", help="keep worlds and logs of the runs")
    against = commands.add_parser("compare", parents=[common, select])
    against.add_argument("--between", nargs=2, metavar=("A", "B"))
    against.add_argument("--all", action="store_true", help="list equal cases, too")
    show = commands.add_parser("table", parents=[common, select])
    show.add_argument("--format", choices=("markdown", "json"), default="markdown")
    commands.add_parser("versions", parents=[common])
    commands.add_parser("detect", parents=[common, machine])
    return result


def pick(what, wanted, available):
    for name in wanted:
        if name not in available:
            raise ProbeError(f"{what} {name} is unknown; there are {', '.join(available)}")


def chosen_versions(arguments):
    known = versions.load()
    pick("version", arguments.version, known)
    return {name: version for name, version in known.items() if not arguments.version or name in arguments.version}


def chosen_probes(arguments):
    known = probes.load()
    pick("probe", arguments.probes, known)
    pick("topic", arguments.topic, sorted({probe.topic for probe in known.values()}))
    pick("family", arguments.family, sorted({family for probe in known.values() for family in probe.families}))
    return {name: probe for name, probe in known.items()
            if (not arguments.probes or name in arguments.probes)
            and (not arguments.topic or probe.topic in arguments.topic)
            and (not arguments.family or set(arguments.family) & set(probe.families))}


def settings(arguments):
    jars = {name: os.environ[version.jar_variable] for name, version in versions.load().items()
            if os.environ.get(version.jar_variable)}
    for item in arguments.jar:
        name, separator, path = item.partition("=")
        if not separator or not Path(path).is_file():
            raise ProbeError(f"--jar {item}: expected <version>=<existing file>")
        jars[name] = path
    work = Path(arguments.work or tempfile.mkdtemp(prefix="circuit-probe-"))
    return runner.Settings(arguments.recordings, work, jars, getattr(arguments, "modules", None),
                           java=arguments.java, memory=arguments.memory, port=arguments.port,
                           keep=getattr(arguments, "keep", False), turns=getattr(arguments, "turns", False)), not arguments.work


def command_list(arguments):
    known = chosen_versions(arguments)
    for name, probe in chosen_probes(arguments).items():
        applies = ", ".join(v if not version.missing(probe.requires) else f"not {v}" for v, version in known.items())
        print(f"{name:32} {'+'.join(probe.families):12} {'+'.join(probe.data['needs']):16} "
              f"{probe.data['minutes']:4} min  {applies}  {probe.data['title']}")
    return 0


def command_run(arguments):
    selected, targets = chosen_probes(arguments), chosen_versions(arguments)
    place, temporary = settings(arguments)
    status = 0
    try:
        if arguments.server == "circuit":
            if not arguments.circuit or not os.access(arguments.circuit, os.X_OK):
                raise ProbeError("--circuit must name an executable circuit-server")
            place.work.mkdir(parents=True, exist_ok=True)
            # A build may replace the binary while probes run.
            place.circuit = Path(tempfile.mkdtemp(prefix="circuit-server-", dir=place.work)) / "circuit-server"
            shutil.copy2(arguments.circuit, place.circuit)
        for name, probe in selected.items():
            for version in targets.values():
                for attempt in range(arguments.retries + 1):
                    result = runner.run_apart(probe, version, arguments.server, place)
                    if not result.failure:
                        break
                    print(f"FAILED   {name} {version} attempt {attempt + 1}: {result.failure}", flush=True)
                states = [row["status"] for row in result.rows.values()]
                counts = ", ".join(f"{states.count(kind)} {kind}" for kind in recording.STATUSES if kind in states)
                bad = result.failure or recording.FAILED in states
                status |= bool(bad)
                print(f"{'FAILED  ' if bad else 'recorded'} {name} {version} {arguments.server}: {counts or 'no case'}",
                      flush=True)
    finally:
        if place.circuit:
            shutil.rmtree(place.circuit.parent, ignore_errors=True)
        if temporary:
            shutil.rmtree(place.work, ignore_errors=True)
    return status


def command_compare(arguments):
    known = versions.load()
    status = 0
    if arguments.between:
        pick("version", arguments.between, known)
        first, second = (known[name] for name in arguments.between)
        pairs = [(("official", first), ("official", second))]
    else:
        pairs = [(("official", version), ("circuit", version)) for version in chosen_versions(arguments).values()]
    for name, probe in chosen_probes(arguments).items():
        for one, two in pairs:
            sides = [recording.read(runner.location(arguments.recordings, kind, version, probe))
                     for kind, version in (one, two)]
            result = compare.compare(*sides, probe.tolerance)
            counts = ", ".join(f"{count} {kind}" for kind, count in result.counts().items() if count)
            print(f"{result.kind.upper():14} {name}  {one[0]} {one[1]} / {two[0]} {two[1]}: {result.reason or counts}")
            for case, sample, kind, detail in result.cases:
                if arguments.all or kind in (compare.DIFFERS, compare.FAILED):
                    print(f"  {kind:14} {case}{f' #{sample}' if sample else ''}  {detail}")
            status |= result.kind not in (compare.SAME, compare.NOT_APPLICABLE)
    return status


def command_table(arguments):
    ledger = json.loads((ROOT / "compatibility/ledger.json").read_text(encoding="utf-8"))
    families = {family["id"]: family["name"] for family in ledger["families"]
                if not arguments.family or family["id"] in arguments.family}
    result = table.build(chosen_probes(arguments), chosen_versions(arguments), arguments.recordings, families)
    print(json.dumps(result, indent=2) if arguments.format == "json" else table.markdown(result), end="\n"
          if arguments.format == "json" else "")
    return 0


def command_versions(arguments):
    status = 0
    for version in chosen_versions(arguments).values():
        problems = manifest_problems(version)
        jar = "jar found" if os.environ.get(version.jar_variable) else f"{version.jar_variable} is not set"
        print(f"{version}  protocol {version.protocol}  {jar}  {'; '.join(problems) or 'agrees with its manifest'}")
        status |= bool(problems)
    return status


def manifest_problems(version):
    """Differences from compatibility/versions; a version that Circuit does not list yet has no manifest."""
    if version.manifest is None:
        return ["no manifest yet"]
    path = ROOT / "compatibility/versions" / f"{version.manifest}.json"
    if not path.is_file():
        return [f"the manifest {version.manifest} is missing"]
    manifest = json.loads(path.read_text(encoding="utf-8"))
    server = next(item for item in manifest["reference_artifacts"] if item["kind"] == "server")
    pairs = {key: manifest[key] for key in ("protocol", "data_version", "java_major", "pack_formats")}
    pairs |= {"version": manifest["release"], "server_sha1": server["sha1"]}
    return [f"{key} is not {value} as in the manifest" for key, value in pairs.items() if version.data[key] != value]


def command_detect(arguments):
    catalogue, status = versions.catalogue(), 0
    place, temporary = settings(arguments)
    if not arguments.version:
        raise ProbeError("detect needs --version")
    try:
        for version in chosen_versions(arguments).values():
            if str(version) not in place.jars:
                raise ProbeError(f"no jar for {version}: set {version.jar_variable} or use --jar")
            place.work.mkdir(parents=True, exist_ok=True)
            directory = Path(tempfile.mkdtemp(prefix=f"detect-{version}-", dir=place.work))
            server = runner.OfficialServer(version, directory / "server", place.jars[str(version)],
                                           place.work / "libraries", place.java, place.memory, port=place.port)
            try:
                with runner.one_official_server(place.work), server:
                    answers = detect.detect(version, server, catalogue)
            finally:
                shutil.rmtree(directory, ignore_errors=True)
            wrong = [answer for answer in answers if answer[1] != answer[2]]
            for what, described, observed in wrong:
                print(f"WRONG  {version} {what}: described {described!r}, observed {observed!r}")
            print(f"{version}: {len(answers) - len(wrong)} of {len(answers)} answers agree. Check by hand:")
            for text in detect.manual(catalogue):
                print(f"  {text}")
            status |= bool(wrong)
    finally:
        if temporary:
            shutil.rmtree(place.work, ignore_errors=True)
    return status


def main():
    # Millions of small samples have no cycles; scanning them again and again takes longer than reading them.
    gc.disable()
    faulthandler.enable()
    arguments = parser().parse_args()
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))   # so that servers and directories are cleaned up
    try:
        return int(globals()[f"command_{arguments.command}"](arguments))
    except ProbeError as error:
        print(f"error: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
