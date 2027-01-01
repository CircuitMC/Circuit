# SPDX-License-Identifier: AGPL-3.0-only
"""Eight foxes per open course, seed 2718, 1500 ticks. A crouch then a rising arc over the obstacle
supports a separate hunting leap. A low crossing without that arc belongs in walking or swimming.
A stalled copy beside a successful one argues against an unconditional block rule. Check damage
against contact and the chicken's position. See probekit.courses for the per-tick column order.
"""
from probekit.courses import prepare, run
