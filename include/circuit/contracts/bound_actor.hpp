// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <cstdint>

namespace circuit::contracts {
// An actor may have disappeared or been replaced between selection and
// application. Pair the short-lived runtime key with its saved identity.
struct BoundActor {
    // Players have no entity-table key. In that case high and low
    // contain the player key from the authorized live roster.
    EntityId id{};
    std::uint64_t high{}, low{};
    DimensionId level{};
    [[nodiscard]] bool valid() const noexcept {
        return (high || low) && valid_dimension(static_cast<std::uint8_t>(level));
    }
    [[nodiscard]] bool same_identity(const BoundActor& other) const noexcept {
        return high == other.high && low == other.low;
    }
    bool operator==(const BoundActor&) const = default;
};
} // namespace circuit::contracts
