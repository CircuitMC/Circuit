// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/evidence/fixture_runner.hpp>

namespace circuit::server {
// The commands fixtures use beyond the evidence library's own model, read by
// the parsers of the live command: `summon` of every entity with its data.
[[nodiscard]] evidence::CommandReader fixture_commands();
} // namespace circuit::server
