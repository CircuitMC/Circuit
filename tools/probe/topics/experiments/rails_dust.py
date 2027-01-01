# SPDX-License-Identifier: AGPL-3.0-only
"""Request minecart_improvements and redstone_experiments together, seed 1729.
If both survive in the saved list and both configuration handshakes, Circuit's
single choice excludes a valid combination. A mismatch identifies which part
of pack selection, login or reopening must filter it.
"""
from topics.experiments.packs import run  # noqa: F401
