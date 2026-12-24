# SPDX-License-Identifier: AGPL-3.0-only
"""Asks an official server the questions of capabilities.json and compares its answers with a description.

This is how a description of a new version is filled in: copy the nearest one, correct what identifies
the version, run `detect`, and correct what it reports.
"""
from . import ProbeError
from .server import REFUSED


def questions(version, catalogue):
    """(what, command, value if accepted, value if refused, value in the description)"""
    for kind, table in (("capability", "capabilities"), ("form", "forms")):
        for key, entry in catalogue[table].items():
            if "detect" in entry:
                rule = entry["detect"]
                yield f"{kind} {key}", rule["command"], rule["accepted"], rule["refused"], version.data[table][key]
    for kind, entry in catalogue["names"].items():
        for key in entry["keys"] if "detect_each" in entry else ():
            name = version.name(kind, key)
            if name is not None:
                yield f"{kind} name {key}", entry["detect_each"].format(name), name, None, name


def manual(catalogue):
    for table in ("capabilities", "forms", "names"):
        for key, entry in catalogue[table].items():
            if "manual" in entry:
                yield f"{key}: {entry['question']} {entry['manual']}"


def detect(version, server, catalogue):
    """[(what, described value, observed value)]"""
    result = []
    if not any(REFUSED in line for line in server.ask("probe_no_such_command")):
        raise ProbeError("this server does not mark refused commands as expected; nothing can be detected")
    for what, command, accepted, refused, described in questions(version, catalogue):
        answer = server.ask(command)
        result.append((what, described, refused if any(REFUSED in line for line in answer) else accepted))
    # Enabling one is refused in a world made without it, but in other words than for an unknown pack.
    result += [(f"feature pack {name}", True, "Unknown data pack" not in " ".join(server.ask(f"datapack enable {name}")))
               for name in (*version.feature_packs, "probe_no_such_pack")]
    if result.pop()[2]:
        raise ProbeError("an unknown data pack is not reported as one; feature packs cannot be detected")
    return result
