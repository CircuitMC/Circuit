// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/random_sequence.hpp>
#include <string_view>

namespace circuit::gameplay {
// The MD5 (RFC 1321) of a sequence's id. Loot tables carry theirs from the
// data layer. A sequence named by a command is only known when it runs.
[[nodiscard]] SequenceIdHash sequence_id_hash(std::string_view id);
} // namespace circuit::gameplay
