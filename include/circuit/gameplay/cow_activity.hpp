// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/entity/uuid.hpp>
#include <cstdint>

namespace circuit::gameplay::animal {

// A controlled adult has a zero speed override, NoGravity and persistence.
// Births get none of those overrides, including after maturity.
enum class CowOrigin : std::uint8_t { stationary, controlled, born };
enum class CowDecision : std::uint8_t { opening, skip, evaluate };

struct CowActivity {
    entity::Uuid target{}; // zero means no courtship, never a valid entity UUID
    CowOrigin origin{};
    CowDecision next{};
    std::uint8_t elapsed{};
    bool operator==(const CowActivity&) const = default;

    void cancel() noexcept {
        target = {};
        elapsed = 0;
    }

    // Logical server startup only. Replaying a checkpoint and its WAL
    // must continue the saved decision phase and elapsed intervals.
    void restart() noexcept {
        next = CowDecision::opening;
        cancel();
    }
};

} // namespace circuit::gameplay::animal
