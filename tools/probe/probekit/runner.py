# SPDX-License-Identifier: AGPL-3.0-only
"""Runs a probe on a server and leaves a recording, whatever happens."""
import fcntl
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import traceback
from contextlib import contextmanager
from pathlib import Path

from . import ProbeError, Unsupported, probes, recording
from .reports import Reports
from .server import CircuitServer, OfficialServer

ROOT = Path(__file__).resolve().parents[3]


def tool_revision():
    git = lambda *command: subprocess.run(["git", "-C", str(ROOT), *command], capture_output=True, text=True)
    head = git("rev-parse", "--short=12", "HEAD")
    if head.returncode:
        return "unknown"
    return head.stdout.strip() + ("+changes" if git("status", "--porcelain", "--", "tools/probe").stdout else "")


def location(recordings, server, version, probe):
    return Path(recordings) / server / str(version) / f"{probe.id}.jsonl"


@contextmanager
def one_official_server(work):
    """An official server takes gigabytes: a second run with the same work directory waits."""
    with open(Path(work) / "official.lock", "w", encoding="utf-8") as handle:
        fcntl.flock(handle, fcntl.LOCK_EX)
        yield


class Settings:
    """Where things are on this machine. Nothing of it is written to a recording."""

    def __init__(self, recordings, work, jars, modules=None, circuit=None, java="java", memory="2G", port=None,
                 keep=False):
        self.recordings, self.work, self.jars = Path(recordings), Path(work), jars
        self.modules, self.circuit, self.java, self.memory = modules, circuit, java, memory
        self.port, self.keep = port, keep

    def server(self, kind, version, probe, directory):
        options = {"world": probe.data.get("world"), "seed": probe.seed, "port": self.port, "modules": self.modules}
        jar = self.jars.get(str(version))
        packs = probe.data.get("feature_packs", [])
        if kind == "official":
            if not jar:
                raise ProbeError(f"no jar for {version}: set {version.jar_variable} or use --jar")
            return OfficialServer(version, directory, jar, self.work / "libraries", self.java, self.memory,
                                  packs=packs, **options)
        if not self.circuit:
            raise ProbeError("no circuit-server binary: use --circuit")
        if len(packs) > 1 or any(pack not in version.feature_packs for pack in packs):
            raise Unsupported("Circuit needs one known built-in experiment")
        return CircuitServer(version, directory, self.circuit, jar, builtin=packs[0] if packs else None, **options)
        if len(packs) > 1:
            raise Unsupported("Circuit accepts one built-in experiment per world")
        return CircuitServer(version, directory, self.circuit, jar, builtin=next(iter(packs), None), **options)


def describe(probe, version, kind):
    return {"probe": probe.id, "revision": probe.revision, "families": probe.families, "version": str(version),
            "protocol": version.protocol, "server": kind, "seed": probe.seed, "samples": probe.samples,
            "tool": tool_revision()}


@contextmanager
def one_run(path):
    """Two runs that write the same recording would destroy each other's rows, so the second one stops.
    The lock ends with the process that holds it; the small file next to the recording stays."""
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path.with_name(f".{path.stem}.lock"), "w", encoding="utf-8") as handle:
        try:
            fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise ProbeError(f"another run is recording {path}") from None
        yield


def run_apart(probe, version, kind, settings):
    """`run` in a process of its own: should the interpreter crash, that is one failed run and not the
    end of the batch, and an older recording does not survive in its place."""
    path = location(settings.recordings, kind, version, probe)
    with one_run(path):
        sys.stdout.flush()
        child = os.fork()
        if child == 0:
            status = 1
            try:
                run(probe, version, kind, settings)
                status = 0
            finally:
                sys.stdout.flush()
                sys.stderr.flush()
                os._exit(status)
        try:
            status = os.waitstatus_to_exitcode(os.waitpid(child, 0)[1])
        except BaseException:
            os.kill(child, signal.SIGTERM)
            os.waitpid(child, 0)
            raise
        if status:
            recording.Writer(path, describe(probe, version, kind)).close(f"the tool ended with status {status}")
        return recording.read(path)


def run(probe, version, kind, settings):
    """Runs once and returns the recording that was written."""
    path = location(settings.recordings, kind, version, probe)
    header = describe(probe, version, kind)
    settings.work.mkdir(parents=True, exist_ok=True)
    if (lacking := version.missing(probe.requires)):
        writer = recording.Writer(path, header)
        writer.row("*", recording.NOT_APPLICABLE, reason=f"requires {lacking}")
        writer.close()
        return recording.read(path)
    directory = Path(tempfile.mkdtemp(prefix=f"{probe.id.replace('/', '-')}-{kind}-{version}-", dir=settings.work))
    writer, failure = None, None
    try:
        try:
            server = settings.server(kind, version, probe, directory / "server")
            writer = recording.Writer(path, {**header, "identity": server.identity})
            module = probe.module() if probe.script else None
            context = probes.Context(probe, version, server, writer,
                                     Reports(version, settings.jars.get(str(version)), settings.work, settings.java,
                                             settings.memory))
            if hasattr(module, "prepare"):
                module.prepare(context)
            if module is None:
                probes.install_pack(context)
            if kind == "official":
                with one_official_server(settings.work), server:
                    execute(module, context)
            else:
                with server:
                    execute(module, context)
        except Unsupported as error:
            # The whole scene cannot be built, so the probe has no case to report.
            writer = writer or recording.Writer(path, header)
            writer.row("*", recording.UNSUPPORTED, reason=error)
        except ProbeError as error:
            failure = str(error)
        except Exception as error:   # a mistake in a probe must end as a failed run, too
            failure = f"{type(error).__name__}: {error}"
            traceback.print_exc()
    except BaseException as error:
        failure = f"interrupted: {type(error).__name__}"
        raise
    finally:
        (writer or recording.Writer(path, header)).close(failure)
        if not settings.keep:
            shutil.rmtree(directory, ignore_errors=True)
    return recording.read(path)


def execute(module, context):
    probe, server = context.probe, context.server
    if "ticks" in probe.data["needs"]:
        server.freeze()
    server.rules(**probe.data.get("rules", {}))
    if "load" in probe.data.get("world", {}):
        server.load(*probe.data["world"]["load"])
    if module:
        module.run(context)
    else:
        probes.ask_cases(context)
