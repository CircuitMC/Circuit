#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Collect identifiers from the official data generator and built-in packs.

Run the pinned server as a black box in a fresh directory. Never launch a
world or extract classes. Only identifiers and file digests leave the job.
"""
from collections import defaultdict
from hashlib import sha256
from io import BytesIO
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
from zipfile import ZipFile


def identifier(name):
    if name.startswith("brigadier:"):
        return name
    if not name.startswith("minecraft:"):
        raise ValueError(f"unexpected registry namespace: {name!r}")
    return name.removeprefix("minecraft:")


def command_paths(node, prefix=""):
    for name, child in sorted(node.get("children", {}).items()):
        segment = f"<{name}>" if child["type"] == "argument" else name
        path = f"{prefix} {segment}".lstrip()
        yield path
        yield from command_paths(child, path)


def report_names(directory):
    def report(name):
        return json.loads((directory / "generated" / "reports" / (name + ".json")).read_bytes())

    names = {}
    for kind, registry in report("registries").items():
        names["registry/" + identifier(kind)] = sorted(map(identifier, registry["entries"]))
    names["command"] = list(command_paths(report("commands")))
    names["server_property"] = sorted(line.split("=", 1)[0] for line in
                                      (directory / "server.properties").read_text().splitlines()
                                      if "=" in line and not line.startswith("#"))
    for name, definition in report("blocks").items():
        # A global state ID is meaningful only within its own release.
        states = [state["id"] for state in definition["states"]]
        names["state/" + identifier(name)] = sorted(states)
    for state, directions in report("packets").items():
        for direction, packets in directions.items():
            phase = "handshaking" if state == "handshake" else state
            names[f"packet/{phase}/{direction}"] = sorted(map(identifier, packets))
    for domain, kinds in report("datapack").items():
        names["pack_format/" + domain] = sorted(kinds)
    return names


def pack_files(archive, manifest):
    """Ordered inputs per logical path, retaining both contributors to a tag."""
    prefix = "data/minecraft/datapacks/"
    vanilla, experiments = {}, defaultdict(dict)
    version = json.loads(archive.read("version.json"))
    if version["id"] != manifest["release"] or version["pack_version"]["data"] != manifest["pack_formats"]["data"]:
        raise ValueError("built-in pack version mismatch")
    for entry in archive.infolist():
        name = entry.filename
        if not name.startswith("data/") or entry.is_dir() or name == "data/.mcassetsroot":
            continue
        target = vanilla
        if name.startswith(prefix):
            experiment, name = name[len(prefix):].split("/", 1)
            target = experiments[experiment]
            if name == "pack.mcmeta":
                meta = json.loads(archive.read(entry))
                if (meta["pack"]["pack_format"] != version["pack_version"]["data"] or
                        meta["features"]["enabled"] != ["minecraft:" + experiment]):
                    raise ValueError(f"inconsistent experiment: {experiment}")
        if name in target or (name != "pack.mcmeta" and not name.startswith("data/minecraft/")):
            raise ValueError(f"unexpected or duplicate resource path: {entry.filename}")
        target[name] = sha256(archive.read(entry)).hexdigest()
    expected = {p["id"] for p in manifest["profiles"]} - {"default"}
    if set(experiments) != expected or any("pack.mcmeta" not in pack for pack in experiments.values()):
        raise ValueError("built-in packs do not match manifest profiles")
    return {"vanilla": vanilla, **experiments}


def collect(manifest):
    version = manifest["release"]
    variable = "CIRCUIT_VANILLA_JAR_" + version.replace(".", "_")
    if not os.getenv(variable):
        raise ValueError(f"{variable} is required for the official inventory")
    jar = Path(os.environ[variable]).read_bytes()
    expected, = [a["sha256"] for a in manifest["reference_artifacts"] if a["kind"] == "server"]
    if sha256(jar).hexdigest() != expected:
        raise ValueError(f"{variable} does not match the pinned server")
    with ZipFile(BytesIO(jar)) as outer:
        nested = outer.read(f"META-INF/versions/{version}/server-{version}.jar")
    with ZipFile(BytesIO(nested)) as archive:
        packs = pack_files(archive, manifest)
    with TemporaryDirectory(prefix="circuit-inventory-") as work:
        directory = Path(work)
        (directory / "server.jar").write_bytes(jar)
        for command in (["-DbundlerMainClass=net.minecraft.data.Main", "-jar", "server.jar", "--reports"],
                        ["-jar", "server.jar", "--initSettings"]):
            subprocess.run(["java", "-Xmx2G", "-XX:ActiveProcessorCount=4", *command], cwd=directory,
                           stdout=subprocess.DEVNULL, stdin=subprocess.DEVNULL, timeout=180, check=True)
        names = report_names(directory)
    return names, packs
