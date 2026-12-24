// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>

namespace circuit::gameplay::merchant {
struct Exchange {
    std::size_t recipe{};
    std::uint8_t first{}, quantity{};
};
// A full result is available only for two matching payment slots. Absent
// second costs require an empty second slot. Alternate orientation follows
// the same matching order as a manual inventory click.
[[nodiscard]] std::optional<Exchange> exchange(const VillageState&, const MerchantSession&);
[[nodiscard]] std::int32_t adjustment(const contracts::MerchantOffer&, int standing, unsigned hero = 0) noexcept;
} // namespace circuit::gameplay::merchant
