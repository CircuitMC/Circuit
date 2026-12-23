// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::village {
// Generated once for a worker's current tier. Prices and components are
// values in the saved trade list, never re-rolled from a view request.
void quote_level(RuleContext&, Entity&);
void restock(VillageState&, std::int64_t now, std::int64_t day_time);
[[nodiscard]] std::int32_t leather_color(LevelRandom&);
[[nodiscard]] int reputation(const VillageState&, contracts::PlayerKey) noexcept;
void gossip(VillageState&, contracts::PlayerKey, GossipType, int value);
[[nodiscard]] int price(const contracts::MerchantOffer&, int reputation, unsigned hero = 0) noexcept;
} // namespace circuit::gameplay::detail::village
