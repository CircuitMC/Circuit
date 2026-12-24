# SPDX-License-Identifier: AGPL-3.0-only
"""The registry reports that the official server generates about itself, kept in the work directory only."""
import json
import os
import subprocess
import tempfile
from pathlib import Path

from . import ProbeError
from .server import file_hash


class Reports:
    def __init__(self, version, jar, work, java="java", memory="2G"):
        self.version, self.jar, self.java, self.memory = version, jar, java, memory
        self.work, self.tables = Path(work).resolve(), None

    def _generate(self, target):
        """Runs the server's own data generator; nothing else is downloaded or read."""
        if not self.jar:
            raise ProbeError(f"names of registry entries need the jar of {self.version}")
        target.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="reports-", dir=self.work) as directory:
            run = subprocess.run(
                [self.java, f"-Xmx{self.memory}", f"-DbundlerRepoDir={self.work / 'libraries' / self.version.server_sha1}",
                 f"-DbundlerMainClass={self.version.path('report_generator')}", "-jar", str(Path(self.jar).resolve()),
                 "--reports", "--output", directory], cwd=directory, capture_output=True, text=True, timeout=1200)
            result = Path(directory) / self.version.path("registries")
            if run.returncode or not result.is_file():
                raise ProbeError(f"the reports of {self.version} were not generated: {(run.stdout + run.stderr)[-300:]}")
            os.replace(result, target)

    def names(self, registry):
        """{number in packets: name} of a built-in registry."""
        if self.tables is None:
            if self.jar and file_hash(self.jar, "sha1") != self.version.server_sha1:
                raise ProbeError(f"the jar for {self.version} is not the one of its description")
            target = self.work / "reports" / self.version.server_sha1 / "registries.json"
            if not target.is_file():
                self._generate(target)
            self.tables = json.loads(target.read_text(encoding="utf-8"))
        if f"minecraft:{registry}" not in self.tables:
            raise ProbeError(f"{self.version} has no registry {registry}")
        return {entry["protocol_id"]: name.removeprefix("minecraft:")
                for name, entry in self.tables[f"minecraft:{registry}"]["entries"].items()}
