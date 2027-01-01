# SPDX-License-Identifier: AGPL-3.0-only
"""Library of the feature probes; see tools/probe/README.md."""

# Raised when a change to this library changes what recordings contain. It is part of every
# recording's revision, so older recordings are then refused instead of being compared.
LIBRARY_REVISION = 2


class ProbeError(Exception):
    """The run could not be carried out. It says nothing about the server's features."""


# The first sample of a scene that Circuit can only read after the next tick.
UNREAD = "not read before the first tick"


class Unsupported(Exception):
    """The server refused a command or input that the probe's version has."""
