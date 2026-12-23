// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/commands.hpp>

namespace circuit::contracts {

bool StoredSummon::assign(Command source) {
    if (source.admission || !valid_dimension(static_cast<std::uint8_t>(source.dimension))) return false;
    const auto& body = source.body;
    if (!contracts::holds_alternative<SpawnItem>(body) && !contracts::holds_alternative<SpawnGroundMob>(body) &&
        !contracts::holds_alternative<SpawnResident>(body) &&
        !contracts::holds_alternative<SpawnSpider>(body) && !contracts::holds_alternative<SpawnCreeper>(body) &&
        !contracts::holds_alternative<SpawnFish>(body) && !contracts::holds_alternative<SpawnZombie>(body) &&
        !contracts::holds_alternative<SpawnSkeleton>(body) && !contracts::holds_alternative<SpawnAnimal>(body) &&
        !contracts::holds_alternative<SummonEntity>(body)) return false;
    if (!supports_extension(source, portal_rules)) return false;
    actor_ = std::make_shared<const Command>(std::move(source));
    return true;
}

bool StoredSummon::in(DimensionId level) const noexcept {
    return actor_ && actor_->dimension == level;
}

bool StoredSummon::operator==(const StoredSummon& other) const {
    return actor_ == other.actor_ || (actor_ && other.actor_ && *actor_ == *other.actor_);
}

bool StoredPlacement::valid_actors() const noexcept {
    if (actors.empty() || actors.size() > max_targets) return false;
    for (const auto& target : actors)
        if ((!target.high && !target.low) || !valid_dimension(static_cast<std::uint8_t>(target.level))) return false;
    if (actors.size() == 1) return true;
    // Check persistent identities and transient keys independently.
    // Sorting a copy of the indices leaves the actual selector order intact.
    std::array<std::uint16_t, max_targets> keys;
    auto end = keys.begin();
    for (std::size_t i = 0; i < actors.size(); ++i) *end++ = static_cast<std::uint16_t>(i);
    std::sort(keys.begin(), end, [&](auto a, auto b) {
        return std::pair{actors[a].high, actors[a].low} < std::pair{actors[b].high, actors[b].low};
    });
    for (auto it = keys.begin() + 1; it != end; ++it)
        if (actors[*it].high == actors[it[-1]].high && actors[*it].low == actors[it[-1]].low) return false;
    std::sort(keys.begin(), end, [&](auto a, auto b) { return actors[a].id < actors[b].id; });
    for (auto it = keys.begin() + 1; it != end; ++it)
        if (actors[*it].id.value && actors[*it].id == actors[it[-1]].id) return false;
    return true;
}

} // namespace circuit::contracts
