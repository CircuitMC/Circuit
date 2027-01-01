# SPDX-License-Identifier: AGPL-3.0-only
"""Replay just the copper subset of clicking_items with the same seed (0), setup,
labels and readouts. One click per distinct combination. A change of oxidation
without unwaxing, only one door half changing, or an unchanged stack or damage
component selects a different transition, propagation or cost rule respectively.
Compare the two listeners separately to identify client-predicted feedback.
"""
from probekit.clicking import run   # noqa: F401
