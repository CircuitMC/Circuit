# SPDX-License-Identifier: AGPL-3.0-only
"""Version descriptions. This module and versions/*.json are the only places that know game versions.

A probe asks a description three kinds of questions, always by name:

  version.can("split_potion_entities")   a capability: does this version have the feature
  version.form("text_component")         which of the known notations it uses
  version.name("rule", "mob_spawning")   what this version calls something

An unknown name is an error, never "no": a misspelled capability must not turn into a skipped probe.
"""
import json
import re
from pathlib import Path

from . import ProbeError

SCHEMA = "circuit-probe-version-1"
DIRECTORY = Path(__file__).resolve().parent.parent / "versions"
CATALOGUE = Path(__file__).resolve().parent.parent / "capabilities.json"
FIELDS = {
    "schema": str, "version": str, "manifest": (str, type(None)), "protocol": int, "data_version": int,
    "java_major": int, "pack_formats": dict, "server_sha1": str, "jar_variable": str,
    "client_version": str, "feature_packs": list, "circuit_bundle": (str, type(None)), "paths": dict, "forms": dict, "names": dict,
    "capabilities": dict,
}


def catalogue(path=CATALOGUE):
    return json.loads(Path(path).read_text(encoding="utf-8"))


class Version:
    def __init__(self, data, known=None):
        known = known or catalogue()
        self.data = data
        problems = [f"{key} is missing" for key in FIELDS if key not in data]
        problems += [f"{key} is not a field of a version description" for key in data if key not in FIELDS]
        problems += [f"{key} has the wrong type" for key, kind in FIELDS.items()
                     if key in data and (not isinstance(data[key], kind) or isinstance(data[key], bool))]
        if not problems:
            problems += self._compare("capability", data["capabilities"], known["capabilities"])
            problems += [f"capability {key} must be true or false" for key, value in data["capabilities"].items()
                         if not isinstance(value, bool)]
            problems += self._compare("form", data["forms"], known["forms"])
            problems += [f"form {key}: {value!r} is not one of {', '.join(known['forms'][key]['values'])}"
                         for key, value in data["forms"].items()
                         if key in known["forms"] and value not in known["forms"][key]["values"]]
            problems += self._compare("kind of names", data["names"], known["names"])
            for kind, names in known["names"].items():
                problems += self._compare(f"{kind} name", data["names"].get(kind, {}), dict.fromkeys(names["keys"]))
            problems += self._compare("path", data["paths"], dict.fromkeys(known["paths"]))
        if data.get("schema") != SCHEMA:
            problems.append(f"the schema is not {SCHEMA}")
        if problems:
            raise ProbeError(f"version description {data.get('version', '?')}: " + "; ".join(problems))
        self.version = data["version"]

    @staticmethod
    def _compare(what, have, want):
        return [f"{what} {key} is not answered" for key in want if key not in have] + \
               [f"{what} {key} is not in capabilities.json" for key in have if key not in want]

    def __str__(self):
        return self.version

    def __getattr__(self, key):
        if key != "data" and key in self.data:
            return self.data[key]
        raise AttributeError(key)

    def _ask(self, table, key, what):
        if key not in table:
            raise ProbeError(f"no {what} is called {key}")
        return table[key]

    def can(self, capability):
        return self._ask(self.data["capabilities"], capability, "capability")

    def form(self, form):
        return self._ask(self.data["forms"], form, "form")

    def path(self, key):
        return self._ask(self.data["paths"], key, "path")

    def name(self, kind, key):
        return self._ask(self._ask(self.data["names"], kind, "kind of names"), key, f"{kind} name")

    def missing(self, conditions):
        """The first condition the version does not meet, or None. A leading '!' asks for the absence."""
        for condition in conditions:
            if self.can(condition.lstrip("!")) == condition.startswith("!"):
                return condition
        return None

    # Notations. A new notation is a new value of a form plus one branch here, and no probe changes.
    def text(self, words):
        """Plain words as a text component inside a command's data argument."""
        quoted = json.dumps(words, ensure_ascii=False)
        return quoted if self.form("text_component") == "snbt" else f"'{quoted}'"

    def item(self, kind, count=1, components=None, key=None):
        """An item in entity or block data. `components` maps a component to its SNBT text."""
        if self.form("item") != "components":
            if components:
                raise ProbeError(f"{self}: item components have no translation to item tags")
            return f'{{id:"minecraft:{kind}",Count:{count}b}}'
        inner = ",".join(f'"minecraft:{name}":{value}' for name, value in (components or {}).items())
        return f'{{id:"minecraft:{kind}",count:{count}{",components:{" + inner + "}" if inner else ""}}}'

    def fill(self, text):
        """Replaces ${kind:key} in a command: ${rule:...}, ${entity:...} and ${text:words}."""
        def one(match):
            kind, key = match.group(1), match.group(2)
            return self.text(key) if kind == "text" else self.name(kind, key)
        return re.sub(r"\$\{([a-z_]+):([^}]*)\}", one, text)


def load(directory=DIRECTORY):
    """All descriptions, oldest protocol first."""
    known = catalogue()
    versions = {}
    for path in sorted(Path(directory).glob("*.json")):
        version = Version(json.loads(path.read_text(encoding="utf-8")), known)
        if path.stem != version.version:
            raise ProbeError(f"{path.name} describes {version}")
        versions[version.version] = version
    if not versions:
        raise ProbeError(f"no version description in {directory}")
    return dict(sorted(versions.items(), key=lambda item: item[1].protocol))
