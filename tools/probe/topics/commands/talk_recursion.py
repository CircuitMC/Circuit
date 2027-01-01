# SPDX-License-Identifier: AGPL-3.0-only
"""How far functions that call themselves get, in which order calls run and what is left undone at the limit."""
from probekit.talk import packs
from probekit.talk import run   # noqa: F401


def prepare(context):
    context.data["defaults"]["packs"]["lab"]["function:lab/long.mcfunction"] = "scoreboard players add #n c 1\n" * 6000
    packs(context)
