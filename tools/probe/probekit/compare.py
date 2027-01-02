# SPDX-License-Identifier: AGPL-3.0-only
"""Compares two recordings of one probe and names the result of every case."""
import math

from . import UNREAD, recording

SAME, DIFFERS, UNSUPPORTED, NOT_APPLICABLE, FAILED = "same", "differs", "unsupported", "not-applicable", "failed"
RESULTS = (SAME, DIFFERS, UNSUPPORTED, NOT_APPLICABLE, FAILED)
# The result of a whole probe is the first of these that any of its cases has.
WORST_FIRST = (FAILED, DIFFERS, UNSUPPORTED, SAME, NOT_APPLICABLE)


def first_difference(a, b, tolerance=0.0, where=""):
    """The place and the two values where two JSON values first differ, or None."""
    number = lambda x: isinstance(x, (int, float)) and not isinstance(x, bool)
    if number(a) and number(b):
        same = a == b or (math.isfinite(a) and math.isfinite(b) and abs(a - b) <= tolerance)
        return None if same else (where, a, b)
    if type(a) is not type(b):
        return where, a, b
    if isinstance(a, dict):
        for key in sorted(a.keys() | b.keys()):
            if key not in a or key not in b:
                return f"{where}.{key}", a.get(key, "(absent)"), b.get(key, "(absent)")
            if (found := first_difference(a[key], b[key], tolerance, f"{where}.{key}")):
                return found
        return None
    if isinstance(a, list):
        if len(b) > 1 and b[0] == [0, UNREAD]:
            a, b = read_later(a, b[1:], tolerance)
        for index, (x, y) in enumerate(zip(a, b)):
            if (found := first_difference(x, y, tolerance, f"{where}[{index}]")):
                return found
        return None if len(a) == len(b) else (f"{where}.length", len(a), len(b))
    return None if a == b else (where, a, b)


def read_later(a, b, tolerance):
    """Samples from the first tick on, for a side that could not read the state before it. Equal
    successors are left out of a recording, so the other side then repeats the first state."""
    if a and isinstance(a[0], list) and a[0][:1] == [0]:
        before, a = a[0][1], a[1:]
        if b and b[0][0] == 1 and (not a or a[0][0] != 1) and not first_difference(before, b[0][1], tolerance):
            b = b[1:]
    return a, b


def short(value, limit=80):
    text = value if isinstance(value, str) else repr(value)
    return text if len(text) <= limit else text[:limit - 3] + "..."


class Result:
    def __init__(self, kind, cases=(), reason=None):
        self.kind = kind
        self.cases = list(cases)   # (case, sample, result, detail)
        self.reason = reason

    def counts(self):
        return {kind: sum(1 for case in self.cases if case[2] == kind) for kind in RESULTS}


def judge(a, b, tolerance):
    states = a["status"], b["status"]
    if recording.FAILED in states:
        return FAILED, a.get("reason") or b.get("reason")
    if recording.NOT_APPLICABLE in states:
        return NOT_APPLICABLE, a.get("reason") if states[0] == recording.NOT_APPLICABLE else b.get("reason")
    if recording.UNSUPPORTED in states:
        return UNSUPPORTED, a.get("reason") if states[0] == recording.UNSUPPORTED else b.get("reason")
    found = first_difference(a["value"], b["value"], tolerance)
    if found is None:
        return SAME, ""
    return DIFFERS, f"{found[0] or 'value'}: {short(found[1])} against {short(found[2])}"


def compare(reference, subject, tolerance=0.0):
    """`reference` is an official recording; `subject` one of Circuit or of another version."""
    for name, side in (("reference", reference), ("subject", subject)):
        if side.failure:
            return Result(FAILED, reason=f"{name}: {side.failure}")
    if reference.header.get("server") != "official":
        return Result(FAILED, reason="the reference is not a recording of an official server")
    for key in recording.IDENTITY:
        if reference.header.get(key) != subject.header.get(key):
            return Result(FAILED, reason=f"the recordings have different values of {key}: "
                                         f"{reference.header.get(key)} and {subject.header.get(key)}")
    if subject.header.get("server") != "official" and reference.header["version"] != subject.header["version"]:
        return Result(FAILED, reason="Circuit is compared with the official server of its own version")
    everywhere = ("*", 0)   # a run that could not build its scene has this one row instead of its cases
    if everywhere in subject.rows and everywhere not in reference.rows:
        subject = recording.Recording(subject.header, dict.fromkeys(reference.rows, subject.rows[everywhere]))
    elif everywhere in reference.rows and everywhere not in subject.rows:
        reference = recording.Recording(reference.header, dict.fromkeys(subject.rows, reference.rows[everywhere]))
    cases = []
    for key in list(reference.rows) + [key for key in subject.rows if key not in reference.rows]:
        a, b = reference.rows.get(key), subject.rows.get(key)
        kind, detail = judge(a, b, tolerance) if a and b else (FAILED, "recorded on one side only")
        cases.append((*key, kind, detail))
    present = {case[2] for case in cases}
    return Result(next(kind for kind in WORST_FIRST if kind in present), cases)
