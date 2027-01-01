# SPDX-License-Identifier: AGPL-3.0-only
"""What a function file says with its lines written in every way, and which files do not load."""
from probekit.talk import packs
from probekit.talk import run   # noqa: F401

LONG = {"very_long": "data modify storage lab:s w set value \"" + "z" * 40000 + "\"\nsay b\n",
        "longest": "data modify storage lab:s w set value \"" + "z" * 1000000 + "\"\nsay b\n",
        "many_parts": "say a" + " \\\n  b" * 3000 + "\n"}


def prepare(context):
    files = context.data["defaults"]["packs"]["lab"]
    files.update({f"function:lab/{name}.mcfunction": text for name, text in LONG.items()})
    packs(context)
