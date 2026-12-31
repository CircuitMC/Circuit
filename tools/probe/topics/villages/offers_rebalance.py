# SPDX-License-Identifier: AGPL-3.0-only
"""The trades that the experiment changes, in every biome."""
from topics.villages import offers


def run(context):
    offers.run(context, jobs=("armorer", "librarian"), biomes=offers.BIOMES, times=60)
