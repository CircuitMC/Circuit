// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/uuid_text.hpp>
#include <compare>
#include <cstdint>

namespace circuit::entity {

// Persistent identity, independent of the logical id used by the rules and
// of any connection's tracking ids. Preserve both halves on a logical rekey.
struct Uuid {
    std::uint64_t high{}, low{};
    [[nodiscard]] std::string text() const { return contracts::uuid_text(high, low); }
    auto operator<=>(const Uuid&) const = default;
};

} // namespace circuit::entity
