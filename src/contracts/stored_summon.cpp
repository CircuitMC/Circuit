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

static bool distinct_actors(const std::vector<BoundActor>& actors) noexcept {
    constexpr auto max_targets = StoredPlacement::max_targets;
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

bool StoredPlacement::valid_actors() const noexcept { return distinct_actors(actors); }

bool LootGrant::valid_request() const noexcept {
    if (source != PlayerKey{} || !recipients.empty() || (executor && !executor->valid())) return false;
    if (mine) {
        return mode == Mode::spawn && !slots && tables.empty() && within_border(destination) &&
            destination.y >= -30'000'000 && destination.y < 30'000'000 && within_border(mine->pos) &&
            mine->pos.y >= -4096 && mine->pos.y < 4096 && !mine->tool.empty() && mine->tool.count == 1;
    }
    return slots && mode == Mode::replace_entity && destination == Vec3{} &&
        !std::signbit(destination.x) && !std::signbit(destination.y) && !std::signbit(destination.z) &&
        (own ? tables.empty() : tables.size() == 1 && valid_storage_id(tables.front())) && slots->first <= 600 &&
        distinct_actors(slots->targets) &&
        slots->count.value_or(1) <= StoredPlacement::max_cells / slots->targets.size();
}

} // namespace circuit::contracts
