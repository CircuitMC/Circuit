# SPDX-License-Identifier: AGPL-3.0-only
"""Replay just the copper subset of clicking_items with the same seed (0), setup,
labels and readouts. One click per distinct combination. A change of oxidation
without unwaxing, only one door half changing, or an unchanged stack or damage
component selects a different transition, propagation or cost rule respectively.
Compare the two listeners separately to identify client-predicted feedback.
"""
from copy import copy
import json
from pathlib import Path

from probekit import clicking


def run(context):
    subset = copy(context)
    subset.data = json.loads((Path(__file__).parent / context.data["sources"][0]).read_text())
    subset.data["cases"] = [dict(case, blocks=blocks) for case in subset.data["cases"]
                            if (blocks := [name for name in case["blocks"] if "copper" in name])]
    clicking.run(subset)
