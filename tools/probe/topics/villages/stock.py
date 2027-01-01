# SPDX-License-Identifier: AGPL-3.0-only
"""Compare complete lists and counts. New components, colors, uses or prices extend Circuit's
catalogue. Changing frequencies without new goods instead tests weights or sampling without
replacement. Missing maps on a structureless flat world say nothing about maps with destinations.
Also visit 16 live traders, eight closes and eight disconnects after a full-inventory
shift-click. Compare the first emerald-only offer with both views, uses, refunds and drops.
A trader without that payment is counted separately.
Seed 373. 400 each of the four focal plains tiers, 32 per other plains tier,
32 per non-plains type at biome-sensitive tiers, eight elsewhere and 400 wandering traders.
"""
from probekit.merchants import stock


def run(context):
    def copies(job, level, biome):
        if biome == "plains":
            return 400 if (job, level) in (("fletcher", 5), ("mason", 4), ("shepherd", 2), ("farmer", 4)) else 32
        return 32 if (job, level) in (("fisherman", 5), ("fletcher", 1), ("cartographer", 2),
                                      ("cartographer", 3), ("cartographer", 5)) else 8
    stock(context, copies)
