# SPDX-License-Identifier: AGPL-3.0-only
"""Probe definitions: topics/<topic>/<name>.json, with an optional <name>.py beside it."""
import hashlib
import importlib.util
import json
import re
from pathlib import Path

from . import LIBRARY_REVISION, ProbeError, Unsupported, recording, versions

SCHEMA = "circuit-probe-1"
TOPICS = Path(__file__).resolve().parent.parent / "topics"
REQUIRED = {"schema": str, "title": str, "families": list, "needs": list, "requires": list, "minutes": (int, float),
            "seed": int, "samples": int}
OPTIONAL = {"tolerance": (int, float), "world": dict, "feature_packs": list, "defaults": dict, "setup": list,
            "ask": list, "cases": list, "rules": dict, "players": list, "pack": dict, "case_files": dict,
            "sources": list}
NEEDS = ("console", "ticks", "client")


class Probe:
    def __init__(self, path, root=TOPICS):
        self.path = Path(path)
        self.id = self.path.relative_to(root).with_suffix("").as_posix()
        self.topic = self.id.split("/")[0]
        self.data = data = json.loads(self.path.read_text(encoding="utf-8"))
        script = self.path.with_suffix(".py")
        self.script = script if script.is_file() else None
        kinds = REQUIRED | OPTIONAL
        problems = [f"{key} is missing" for key in REQUIRED if key not in data]
        problems += [f"unknown field {key}" for key in data if key not in kinds]
        problems += [f"{key} has the wrong type" for key in data if key in kinds and not isinstance(data[key], kinds[key])]
        if not problems:
            problems += [f"{family} is not a ledger family" for family in data["families"]
                         if not re.fullmatch(r"V(0[1-9]|[12]\d|3[0-6])", family)]
            problems += [f"unknown need {need}" for need in data["needs"] if need not in NEEDS]
            if data["schema"] != SCHEMA or not data["families"] or not data["needs"] or data["samples"] < 1:
                problems.append("schema, families, needs or samples is wrong")
            if bool(self.script) == ("ask" in data):
                problems.append("a probe has either a script or 'ask'")
            for name in data.get("sources", []):
                if not isinstance(name, str) or Path(name).is_absolute() or not (self.path.parent / name).is_file():
                    problems.append(f"expected a relative source file, got {name!r}")
            names = [case["name"] for case in data.get("cases", [])]
            problems += [f"case {name!r} appears twice" for name in sorted({n for n in names if names.count(n) > 1})]
        if problems:
            raise ProbeError(f"probe {self.id}: " + "; ".join(problems))
        self.families, self.requires = data["families"], data["requires"]
        self.seed, self.samples, self.tolerance = data["seed"], data["samples"], data.get("tolerance", 0)

    @property
    def revision(self):
        """Changes with the probe's own files and with LIBRARY_REVISION. Titles do not matter, but
        a rule that is simple enough to trust is worth more than a few recordings."""
        digest = hashlib.sha256(str(LIBRARY_REVISION).encode())
        for path in (self.path, self.script, *(self.path.parent / name for name in self.data.get("sources", ()))):
            digest.update(b"\0" + (path.read_bytes() if path else b""))
        # Shared measurements can evolve without invalidating unrelated recordings.
        for helper in versions.catalogue()["creature_trials"].get(self.id, ()):
            digest.update(b"\0" + Path(__file__).with_name(helper + ".py").read_bytes())
            if helper == "courses":
                from .courses import trials
                digest.update(b"\0" + json.dumps(list(trials(self.data["cases"]))).encode())
        return digest.hexdigest()[:16]

    def module(self):
        spec = importlib.util.spec_from_file_location("probe_" + re.sub(r"\W", "_", self.id), self.script)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        return module


def load(root=TOPICS):
    return {probe.id: probe for probe in (Probe(path, root) for path in sorted(Path(root).glob("*/*.json")))}


class Context:
    """What a probe's functions get: the version, the server, the registry
    reports, the probe's data and `case`."""

    def __init__(self, probe, version, server, writer, reports=None):
        self.probe, self.version, self.server, self.writer = probe, version, server, writer
        self.reports = reports
        self.data = probe.data

    def case(self, name, function, requires=(), sample=0):
        """Runs `function` and records the JSON value it returns, or why there is none."""
        if (lacking := self.version.missing(requires)):
            self.writer.row(name, recording.NOT_APPLICABLE, reason=f"requires {lacking}", sample=sample)
            return
        try:
            value = function()
            if value is None:
                raise ProbeError("the probe returned no value")
        except Unsupported as error:
            self.writer.row(name, recording.UNSUPPORTED, reason=error, sample=sample)
        except ProbeError as error:
            self.writer.row(name, recording.FAILED, reason=error, sample=sample)
            if self.server.process.poll() is not None:
                raise
        else:
            self.writer.row(name, recording.OBSERVED, value, sample=sample)


def capture(function):
    """Runs `function` now and returns a function with the same outcome, to be recorded as a case of its own.
    So a part that a server does not support does not hide the others."""
    try:
        value = function()
        return lambda: value
    except (Unsupported, ProbeError) as error:
        outcome = error

        def again():
            raise outcome
        return again


def substitute(template, version, fields):
    """${field} becomes a field of the case, JSON unless it is text; ${kind:key} is asked of the version."""
    def one(match):
        if match.group(1) not in fields:
            raise ProbeError(f"the case has no field {match.group(1)}")
        value = fields[match.group(1)]
        return value if isinstance(value, str) else json.dumps(value, separators=(",", ":"))
    return version.fill(re.sub(r"\$\{([a-z_]+)\}", one, template))


def case_fields(data):
    """The fields of every case. ${id} is c0, c1, ... and names the case's own files in the data pack."""
    return [{**data.get("defaults", {}), **case, "id": f"c{number}"} for number, case in enumerate(data["cases"])]


def install_pack(context):
    """The data pack of a probe without a script. `pack` holds the files that all cases share; `case_files`
    says which field of a case becomes which file. A file is needed where a command given the same JSON
    would read it as SNBT, which has other number types."""
    data, version = context.data, context.version
    files = dict(data.get("pack", {}))
    for path, field in data.get("case_files", {}).items():
        files.update({substitute(path, version, fields): fields[field] for fields in case_fields(data)
                      if field in fields and not version.missing(fields.get("requires", ()))})
    if files:
        context.server.pack("probe", files)


def ask_cases(context):
    """The probe without a script: every case sets a scene up and asks the same commands."""
    data, version, server = context.data, context.version, context.server
    for player in data.get("players", []):
        server.join(player)
    server.setup(*(version.fill(command) for command in data.get("setup", [])))
    for fields in case_fields(data):

        def run():
            server.setup(*(substitute(command, version, fields) for command in fields.get("setup", [])))
            if "advance" in fields:
                server.sprint(fields["advance"])
            server.setup(*(substitute(command, version, fields) for command in fields.get("then", [])))
            answers = [server.ask(substitute(command, version, fields)) for command in fields.get("ask", data["ask"])]
            if not any(answers):
                raise ProbeError("no command of the case was answered, so nothing was observed")
            return answers
        for sample in range(context.probe.samples):
            context.case(fields["name"], run, fields.get("requires", ()), sample)
