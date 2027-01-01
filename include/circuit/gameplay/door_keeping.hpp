// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <array>
#include <cstdint>
#include <optional>

namespace circuit::gameplay {

// The doors that a villager, a piglin or a piglin brute has in mind, to close
// them behind it. An official server never saves them.
struct DoorKeeping {
    static constexpr std::uint8_t pause = 20;
    // The cell it was on its way to when it last looked for doors, and the
    // turns until it looks again after it has reached that cell.
    std::optional<contracts::BlockPos> ahead{};
    std::uint8_t wait{};
    // Lower halves. Each look forgets the doors that are not beside the cell
    // just reached, so there are never more than two.
    std::array<std::optional<contracts::BlockPos>, 2> doors{};

    [[nodiscard]] bool empty() const noexcept { return *this == DoorKeeping{}; }
    [[nodiscard]] bool valid() const noexcept {
        const auto real = [](const std::optional<contracts::BlockPos>& p) {
            return !p || (contracts::within_border(*p) && p->y >= -4096 && p->y <= 4096);
        };
        return real(ahead) && real(doors[0]) && real(doors[1]) && ahead.has_value() == (wait != 0) && wait <= pause &&
               (ahead || !doors[0]) && (doors[0] || !doors[1]) && (!doors[1] || doors[0] != doors[1]);
    }
    bool operator==(const DoorKeeping&) const = default;
};

} // namespace circuit::gameplay
