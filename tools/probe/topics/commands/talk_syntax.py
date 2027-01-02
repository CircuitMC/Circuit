# SPDX-License-Identifier: AGPL-3.0-only
"""One case for every command: paths that end early, go on too long or carry a text their argument refuses."""
from probekit.syntax import misreadings
from probekit.talk import converse
from probekit.talk import packs as prepare   # noqa: F401

START = ["~ scoreboard objectives add o dummy", "~ team add red", '~ bossbar add t:a "x"', "~ data merge storage t:a {a:1}",
         "~ tp @s 0.5 -60 0.5", "~ setblock 1 -60 1 chest", "~ advancement grant @s everything", "# the values accepted elsewhere exist"]


def run(context):
    groups = misreadings(context.reports.commands(), skip=("gamerule",))
    converse(context, [{"name": "start", "lines": START}, *({"name": name, "lines": lines} for name, lines in sorted(groups.items()))])
