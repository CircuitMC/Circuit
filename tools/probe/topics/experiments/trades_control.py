# SPDX-License-Identifier: AGPL-3.0-only
"""Seed 1729. Repeat the same 40 draws per level, 80 traders and customer trials.
Differences here give the baseline variation in prices, promotions, use limits
and second payments before attributing a change to trade rebalance.
"""
from topics.experiments.trades import run  # noqa: F401
