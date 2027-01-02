# SPDX-License-Identifier: AGPL-3.0-only
"""The server of a campaign: starts it on a generated or flat world, measures it, kills it, starts it again."""
import json
import math
import os
import queue
import re
import shutil
import signal
import subprocess
import sys
import threading
import time
import uuid
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "probe"))
from probekit import ProbeError, versions                                    # noqa: E402
from probekit.server import EXIT, FLAT, _end_with_parent, file_hash, free_port, offline_uuid   # noqa: E402

HERE = Path(__file__).resolve().parent
# What a healthy server never prints. A withdrawn input and a repaired world are faults as well.
FAULT = re.compile(r"FAULT |Presentation mismatch|cannot execute|withdr[ae]wn?|^circuit-server: |terminate called|"
                   r"AddressSanitizer|runtime error:|Assertion|Exception in server tick loop|Encountered an unexpected exception|"
                   r"Internal Exception|Ticking (entity|block entity)")
SPAN = re.compile(r"P50:? ([\d.]+).*?P95:? ([\d.]+).*?P99:? ([\d.]+)", re.I | re.S)


class Host:
    """One server process at a time on one world. `kind` is circuit or official."""

    def __init__(self, kind, version, work, binary=None, seed=20261223, flat=False, settings=None):
        self.kind, self.version, self.seed, self.flat = kind, version, seed, flat
        self.work = Path(work).resolve()
        if self.work.exists():
            raise ProbeError(f"{self.work} already exists; a campaign starts with its own directory")
        self.work.mkdir(parents=True)
        self.world, self.port, self.settings = self.work / "world", free_port(), dict(settings or {})
        jar = os.environ.get(version.jar_variable)
        if not jar:
            raise ProbeError(f"set {version.jar_variable} to the official server jar of {version}")
        self.jar = Path(jar).resolve()
        if kind == "circuit":
            # A build during the campaign must not replace the program between two starts.
            self.binary = self.work / "circuit-server"
            shutil.copy2(binary, self.binary)
            self.identity = file_hash(self.binary)
        else:
            self.identity = file_hash(self.jar, "sha1")
        self.lines, self.samples, self.faults, self.runs = [], [], [], []
        self.process, self.changed, self.begin = None, threading.Condition(), time.monotonic()

    def properties(self):
        reports = self.version.jar_variable.replace("VANILLA_JAR", "BIOME_REPORTS")
        lines = {"online-mode": "false", "port": self.port, "level-seed": self.seed, "difficulty": "normal"}
        if self.kind == "circuit":
            lines |= {"bind-address": "127.0.0.1", "world-directory": self.world, "on-fault": "stop",
                      "entity-namespace": uuid.uuid5(uuid.NAMESPACE_URL, "circuit-campaign"),
                      "vanilla-server-jar": self.jar, "allow-local-commands": "true", "max-players": 64,
                      "allow-flight": "true", "player-rules": "v15" if self.flat else "survival"}
            if not self.flat:
                if not os.environ.get(reports):
                    raise ProbeError(f"a generated world needs {reports}")
                lines["biome-reports"] = os.environ[reports]
        else:
            lines |= {"server-ip": "127.0.0.1", "server-port": self.port, "enforce-secure-profile": "false",
                      "max-players": 64, "view-distance": 6, "simulation-distance": 4, "max-tick-time": -1,
                      "spawn-protection": 0, "allow-flight": "true"}
            del lines["port"]
        if self.flat:
            lines |= {"generator-settings": json.dumps(FLAT, separators=(",", ":")), "spawn-monsters": "true",
                      "level-type": "minecraft:flat" if self.kind == "circuit" else "minecraft\\:flat"}
        return lines | self.settings

    def start(self, timeout=900):
        text = "".join(f"{key}={value}\n" for key, value in self.properties().items())
        if self.kind == "circuit":
            (self.work / "circuit.properties").write_text(text, encoding="utf-8")
            command = [str(self.binary), "--serve", "--console", "--game-version", self.version.circuit_bundle,
                       "--config", str(self.work / "circuit.properties")]
            ready = r"^Serving "
        else:
            (self.work / "server.properties").write_text(text, encoding="utf-8")
            (self.work / "eula.txt").write_text("eula=true\n", encoding="utf-8")
            (self.work / "ops.json").write_text(json.dumps([
                {"uuid": offline_uuid(name), "name": name, "level": 4, "bypassesPlayerLimit": True}
                for name in self.names]), encoding="utf-8")
            command = ["java", "-Xmx3G", f"-DbundlerRepoDir={self.work / 'libraries'}", "-jar", str(self.jar), "nogui"]
            ready = r"\]: Done \("
        at, begin = len(self.lines), time.monotonic()
        self.process = subprocess.Popen(command, cwd=self.work, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT, text=True, bufsize=1, errors="replace",
                                        start_new_session=True, preexec_fn=_end_with_parent)
        self.reader = threading.Thread(target=self._read, args=(self.process,), daemon=True)
        self.reader.start()
        line = self.wait(ready, at, timeout)
        self.runs.append({"started": self.clock(), "seconds": round(time.monotonic() - begin, 1), "line": line})
        if self.kind == "circuit":
            self.say("tick rate 20")     # from here on `tick query` reports percentiles
        return line

    names = ()

    def _read(self, process):
        with open(self.work / "server.log", "a", encoding="utf-8") as log:
            for line in process.stdout:
                log.write(line)
                log.flush()
                line = line.rstrip("\n")
                with self.changed:
                    self.lines.append(line)
                    if FAULT.search(line):
                        self.faults.append(line[:600])
                    self.changed.notify_all()
        process.wait()
        with self.changed:
            self.lines.append(EXIT)
            self.changed.notify_all()

    def wait(self, pattern, at, timeout):
        pattern, deadline = re.compile(pattern), time.monotonic() + timeout
        with self.changed:
            while True:
                while at < len(self.lines):
                    if self.lines[at] == EXIT:
                        raise ProbeError(f"the server ended with status {self.process.poll()}: "
                                         + " | ".join(self.lines[-5:-1])[-800:])
                    if pattern.search(self.lines[at]):
                        return self.lines[at]
                    at += 1
                if (left := deadline - time.monotonic()) <= 0:
                    raise ProbeError(f"no line {pattern.pattern!r} in {timeout} s")
                self.changed.wait(min(left, 1))

    def say(self, line):
        try:
            self.process.stdin.write(line + "\n")
            self.process.stdin.flush()
        except (BrokenPipeError, ValueError) as error:
            raise ProbeError(f"the server closed its console: {error}") from error

    def ask(self, line, ready, timeout=120):
        at = len(self.lines)
        self.say(line)
        return self.wait(ready, at, timeout)

    def alive(self):
        if self.process.poll() is not None:
            raise ProbeError(f"the server ended with status {self.process.poll()}: " + " | ".join(self.lines[-5:-1])[-800:])

    def clock(self):
        return round(time.monotonic() - self.begin, 1)

    def measure(self):
        """Resident memory, and the tick times the server reports of its last hundred ticks."""
        self.alive()
        status = Path(f"/proc/{self.process.pid}/status").read_text(encoding="utf-8")
        sample = {"at": self.clock(), "rss": int(re.search(r"VmRSS:\s+(\d+)", status)[1]) // 1024,
                  "threads": int(re.search(r"Threads:\s+(\d+)", status)[1]),
                  "disk": sum(p.stat().st_size for p in self.world.rglob("*") if p.is_file()) >> 20}
        at = len(self.lines)
        self.say("tick query")
        self.wait(r"^Tick \d+, players" if self.kind == "circuit" else r"P50", at, 300)
        if match := SPAN.search("\n".join(self.lines[at:])):
            sample |= dict(zip(("p50", "p95", "p99"), map(float, match.groups())))
        self.samples.append(sample)
        return sample

    def stop(self, timeout=600):
        if self.process and self.process.poll() is None:
            self.say("stop")
            try:
                status = self.process.wait(timeout)
            except subprocess.TimeoutExpired:
                self.process.kill()
                raise ProbeError(f"the server did not stop in {timeout} s") from None
            self.reader.join(30)
            if status:
                raise ProbeError(f"the server stopped with status {status}: " + " | ".join(self.lines[-5:-1])[-800:])

    def kill(self):
        """What a crash of the process leaves behind; the world must come back from its files."""
        os.kill(self.process.pid, signal.SIGKILL)
        self.process.wait()
        self.reader.join(30)

    def close(self):
        if self.process and self.process.poll() is None:
            self.process.kill()
            self.process.wait()

    def memory(self):
        """Growth over the second half of each run in MiB an hour: loading a world is no leak."""
        result = []
        for n, run in enumerate(self.runs):
            last = self.runs[n + 1]["started"] if n + 1 < len(self.runs) else math.inf
            part = [s for s in self.samples if run["started"] <= s["at"] < last]
            half = part[len(part) // 2:]
            entry = {"first": part[0]["rss"], "last": part[-1]["rss"], "peak": max(s["rss"] for s in part)} if part else {}
            if len(half) > 3 and half[-1]["at"] - half[0]["at"] >= 120:
                mean_t = sum(s["at"] for s in half) / len(half)
                mean_m = sum(s["rss"] for s in half) / len(half)
                slope = sum((s["at"] - mean_t) * (s["rss"] - mean_m) for s in half) / sum((s["at"] - mean_t) ** 2 for s in half)
                entry["growth"] = round(slope * 3600)
            result.append(entry)
        return result

    def timing(self):
        result = {}
        for key in ("p50", "p95", "p99"):
            values = sorted(s[key] for s in self.samples if key in s)
            if values:
                result[key] = {"median": values[len(values) // 2], "worst": values[-1]}
        return result


class Bots:
    """The player process. One request at a time; it answers with a JSON line, and its notes go to the log."""

    def __init__(self, host, role, names, **options):
        modules = os.environ.get("CIRCUIT_PROBE_NODE_MODULES")
        if not modules or not (Path(modules) / "mineflayer").is_dir():
            raise ProbeError("CIRCUIT_PROBE_NODE_MODULES must name a node_modules directory with mineflayer")
        self.host, self.answers = host, queue.Queue()
        host.names = tuple(names)
        start = {"host": "127.0.0.1", "port": host.port, "version": host.version.client_version, "names": list(names),
                 "seed": host.seed, **options}
        self.process = subprocess.Popen(["node", str(HERE / role), json.dumps(start)], stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, stderr=open(host.work / "bots.err", "a"), text=True,
                                        bufsize=1, env=os.environ | {"NODE_PATH": modules}, preexec_fn=_end_with_parent)
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        with open(self.host.work / "bots.log", "a", encoding="utf-8") as log:
            for line in self.process.stdout:
                if line.startswith("{"):
                    self.answers.put(json.loads(line))
                else:
                    log.write(f"{self.host.clock()} {line}")
                    log.flush()
        self.answers.put(None)

    def ask(self, op, timeout=600, each=10, **values):
        """Waits for the answer and measures the server meanwhile, so that a dead one is noticed at once."""
        self.process.stdin.write(json.dumps({"op": op, **values}) + "\n")
        self.process.stdin.flush()
        deadline, sample = time.monotonic() + timeout, time.monotonic() + each
        while True:
            try:
                answer = self.answers.get(timeout=1)
            except queue.Empty:
                self.host.alive()
                if time.monotonic() > sample:
                    self.host.measure()
                    sample = time.monotonic() + each
                if time.monotonic() > deadline:
                    raise ProbeError(f"the players did not finish {op} {values.get('name', '')} in {timeout} s") from None
                continue
            if answer is None:
                raise ProbeError("the player process ended: " + (self.host.work / "bots.err").read_text()[-800:])
            if "error" in answer:
                raise ProbeError(f"{op} {values.get('name', '')}: {answer['error']}")
            return answer["result"]

    def close(self):
        if self.process.poll() is None:
            self.process.kill()
            self.process.wait()


def version_of(name):
    return versions.load()[name]
