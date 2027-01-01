# SPDX-License-Identifier: AGPL-3.0-only
"""The text that the continued lines of a function make, calls of functions that are missing, and the longest line."""
from probekit.talk import packs
from probekit.talk import run   # noqa: F401

LIMIT = 2000000   # characters of a command in a function, by the wiki
START = "data modify storage lab:s v set value "


def prepare(context):
    def line(length):
        return START + "z" * (length - len(START))
    part = "z" * 1000 + "\\\n"
    texts = {"below": line(LIMIT - 1), "at": line(LIMIT), "above": line(LIMIT + 1), "far": line(LIMIT + 100000),
             "parts": START + part * 1999 + "z", "parts_above": START + part * 2000 + "z"}
    context.data["defaults"]["packs"]["lab"].update({f"function:lab/{name}.mcfunction": text + "\n" for name, text in texts.items()})
    packs(context)
