# SPDX-License-Identifier: AGPL-3.0-only
"""World seed zero, 24 trials resetting with seeds 5 through 28, uniform arm.
Compare draw pairs with the control at equal sample numbers. A consistent one-place shift
supports shared consumption. Matching pairs support separate streams only if the control
repeats on fresh worlds. Diverging controls make the stream question inconclusive.
"""
from probekit.draws import prepare, run
