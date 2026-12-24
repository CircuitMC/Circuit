# SPDX-License-Identifier: AGPL-3.0-only
"""Recordings: JSON lines with a header, one row per case and sample, and an end line.

The end line is the proof of a complete run. A file without it, or whose end says so,
is a failed run and never evidence of anything else.
"""
import json
import os
from pathlib import Path

from . import ProbeError

SCHEMA = "circuit-probe-recording-1"
OBSERVED, UNSUPPORTED, NOT_APPLICABLE, FAILED = "observed", "unsupported", "not-applicable", "failed"
STATUSES = (OBSERVED, UNSUPPORTED, NOT_APPLICABLE, FAILED)
# What two recordings must share before their rows may be compared.
IDENTITY = ("probe", "revision", "seed", "samples")


def line(record):
    return json.dumps(record, ensure_ascii=False, separators=(",", ":"), sort_keys=True) + "\n"


class Writer:
    """Writes beside the target and moves the file there when it is closed."""

    def __init__(self, path, header):
        self.path = Path(path)
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self.part = self.path.with_name(self.path.name + ".part")
        self.file = open(self.part, "w", encoding="utf-8")
        self.rows = 0
        self.seen = set()
        self.file.write(line({"record": "header", "schema": SCHEMA, **header}))

    def row(self, case, status, value=None, reason=None, sample=0):
        if status not in STATUSES:
            raise ProbeError(f"{status} is not a status")
        if (case, sample) in self.seen:
            raise ProbeError(f"case {case!r} sample {sample} was recorded twice")
        self.seen.add((case, sample))
        record = {"record": "case", "case": case, "sample": sample, "status": status}
        if status == OBSERVED:
            record["value"] = value
        else:
            record["reason"] = str(reason)
        self.file.write(line(record))
        self.file.flush()
        self.rows += 1

    def close(self, failure=None):
        end = {"record": "end", "rows": self.rows, "complete": failure is None}
        if failure is not None:
            end["reason"] = str(failure)
        self.file.write(line(end))
        self.file.close()
        os.replace(self.part, self.path)


class Recording:
    def __init__(self, header, rows, failure=None):
        self.header = header
        self.rows = rows
        self.failure = failure


def read(path):
    """Reads and checks a recording. Damage and missing parts end as `failure`, not as an exception."""
    path = Path(path)
    if not path.is_file():
        return Recording({}, {}, "no recording")
    header, rows, failure, end = {}, {}, None, None
    try:
        for number, text in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            record = json.loads(text)
            kind = record["record"]
            if (kind == "header") != (number == 1) or end is not None:
                raise ValueError(f"line {number}: unexpected {kind}")
            if kind == "header":
                if record["schema"] != SCHEMA:
                    raise ValueError(f"the schema is not {SCHEMA}")
                header = record
            elif kind == "case":
                key = record["case"], record["sample"]
                if key in rows or record["status"] not in STATUSES:
                    raise ValueError(f"line {number}: a repeated case or an unknown status")
                record["value" if record["status"] == OBSERVED else "reason"]
                rows[key] = record
            elif kind == "end":
                end = record
            else:
                raise ValueError(f"line {number}: unknown record {kind}")
        if end is None:
            failure = "the recording stops before its end"
        elif end["rows"] != len(rows):
            failure = "rows are missing"
        elif not end["complete"]:
            failure = end["reason"]
        elif not rows:
            failure = "the recording has no case"
    except (ValueError, KeyError, TypeError) as error:
        failure = f"damaged recording: {error!r}"
    return Recording(header, rows, failure)
