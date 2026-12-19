// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <bit>
#include <cstdint>
#include <optional>

namespace circuit::gameplay {

// Persistence set by a name tag is stored separately on the display.
// A disk record can request persistence without ever having had a name.
struct EndermiteTraits {
    bool no_ai{}, no_gravity{}, persistent{}, left_handed{};
    std::uint8_t restored_hurt{};
    std::optional<std::int32_t> extended_lifetime{};
    std::optional<double> follow_bonus{};

    [[nodiscard]] bool present() const noexcept {
        return no_ai || no_gravity || persistent || left_handed || restored_hurt || extended_lifetime || follow_bonus;
    }
    [[nodiscard]] bool operator==(const EndermiteTraits& other) const noexcept {
        return no_ai == other.no_ai && no_gravity == other.no_gravity && persistent == other.persistent &&
               left_handed == other.left_handed && restored_hurt == other.restored_hurt &&
               extended_lifetime == other.extended_lifetime && follow_bonus.has_value() == other.follow_bonus.has_value() &&
               (!follow_bonus || std::bit_cast<std::uint64_t>(*follow_bonus) ==
                                 std::bit_cast<std::uint64_t>(*other.follow_bonus));
    }
};

} // namespace circuit::gameplay
