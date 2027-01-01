# SPDX-License-Identifier: AGPL-3.0-only
"""The births of creatures/births by the world itself and by a spawner instead of a command."""
from topics.creatures import births


def prepare(context):
    births.prepare(context)


def run(context):
    births.run(context, places=True)
