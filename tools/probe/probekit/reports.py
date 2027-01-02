# SPDX-License-Identifier: AGPL-3.0-only
"""The registry reports that the official server generates about itself, kept in the work directory only."""
import json
import os
import subprocess
import tempfile
import zipfile
from pathlib import Path

from . import ProbeError
from .server import file_hash


class Reports:
    def __init__(self, version, jar, work, java="java", memory="2G"):
        self.version, self.jar, self.java, self.memory = version, jar, java, memory
        self.work, self.tables, self.blocks = Path(work).resolve(), None, None

    def _report(self, name):
        """The report `name` of the version's description, generated once per jar."""
        if self.jar and file_hash(self.jar, "sha1") != self.version.server_sha1:
            raise ProbeError(f"the jar for {self.version} is not the one of its description")
        directory = self.work / "reports" / self.version.server_sha1
        target = directory / f"{name}.json"
        if not target.is_file():
            self._generate(directory, name)
        return json.loads(target.read_text(encoding="utf-8"))

    def _generate(self, target, name):
        """Runs the server's own data generator; nothing else is downloaded or read."""
        if not self.jar:
            raise ProbeError(f"names of registry entries need the jar of {self.version}")
        target.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="reports-", dir=self.work) as directory:
            run = subprocess.run(
                [self.java, f"-Xmx{self.memory}", f"-DbundlerRepoDir={self.work / 'libraries' / self.version.server_sha1}",
                 f"-DbundlerMainClass={self.version.path('report_generator')}", "-jar", str(Path(self.jar).resolve()),
                 "--reports", "--output", directory], cwd=directory, capture_output=True, text=True, timeout=1200)
            result = Path(directory) / self.version.path(name)
            if run.returncode or not result.is_file():
                raise ProbeError(f"the reports of {self.version} were not generated: {(run.stdout + run.stderr)[-300:]}")
            os.replace(result, target / f"{name}.json")

    def names(self, registry):
        """{number in packets: name} of a built-in registry."""
        if self.tables is None:
            self.tables = self._report("registries")
        if f"minecraft:{registry}" not in self.tables:
            raise ProbeError(f"{self.version} has no registry {registry}")
        return {entry["protocol_id"]: name.removeprefix("minecraft:")
                for name, entry in self.tables[f"minecraft:{registry}"]["entries"].items()}

    def commands(self):
        """The command tree of the report: nodes with type, children, executable, parser, properties and redirect."""
        return self._report("commands")

    def resources(self, directory):
        """The ids of the built-in data pack files below `directory`, e.g. loot_table."""
        if not self.jar or file_hash(self.jar, "sha1") != self.version.server_sha1:
            raise ProbeError(f"names of built-in data files need the jar of {self.version}")
        with zipfile.ZipFile(self.jar) as outer:
            inner = next(name for name in outer.namelist() if name.startswith("META-INF/versions/") and name.endswith(".jar"))
            with outer.open(inner) as stream, zipfile.ZipFile(stream) as server:
                prefix = f"data/minecraft/{directory}/"
                return sorted(name.removeprefix(prefix).removesuffix(".json") for name in server.namelist()
                              if name.startswith(prefix) and name.endswith(".json"))

    def default_states(self):
        """{block: its default state} in the form of states()."""
        states = self.states()
        return {name.removeprefix("minecraft:"): states[state["id"]] for name, block in self._report("blocks").items()
                for state in block["states"] if state.get("default")}

    def states(self):
        """{number in packets: name[property=value,...]} of every block state, the properties in order."""
        if self.blocks is None:
            self.blocks = {}
            for name, block in self._report("blocks").items():
                for state in block["states"]:
                    properties = ",".join(f"{key}={value}" for key, value in sorted(state.get("properties", {}).items()))
                    self.blocks[state["id"]] = name.removeprefix("minecraft:") + (f"[{properties}]" if properties else "")
        return self.blocks
