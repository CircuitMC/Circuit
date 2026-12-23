// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/random_sequence.hpp>

namespace circuit::gameplay {

// Seeded chests use the level algorithm privately. Named tables use a
// stored world sequence. Do not seed one generator with a draw from the other.
struct RewardRandom {
    LevelRandom level{};
    std::optional<RandomSequence> named{};
    int next_int(int n) { return named ? named->next_int(n) : level.next_int(n); }
    float next_float() { return named ? named->next_float() : level.next_float(); }
    bool next_boolean() { return named ? (named->next_long() & 1U) != 0 : level.next_boolean(); }
};

struct RewardEntity {
    std::string_view type{}, variant{}, color{}, vehicle{};
    std::int32_t size{};
    bool sheared{}, burning{}, baby{}, open_water{}, captain{}, smelts_loot{};
};

struct RewardContext {
    RewardEntity subject{}, attacker{}, direct{};
    std::string_view damage{};
    float luck{};
    bool killed_by_player{};
    std::int32_t looting{};
    std::optional<std::int64_t> day_time{};
    std::optional<bool> raining{}, thundering{};
    std::string_view biome{};
    std::optional<contracts::DimensionId> dimension{};
    std::optional<contracts::BlockPos> position{};
    // The caller stages site selection and map ids with its private roll.
    // A validity probe without a location never produces a world map.
    std::function<std::optional<contracts::ComponentPatch>()> treasure_map{};
};

// A table is fully resolved before it can be placed in a sealed inventory.
// A successful roll may still yield no stacks. A failed roll publishes
// neither partial stacks nor the draws used to build them.
class RewardTable {
public:
    virtual ~RewardTable() = default;
    [[nodiscard]] virtual const std::string& sequence() const noexcept = 0;
    [[nodiscard]] virtual SequenceIdHash sequence_hash() const noexcept = 0;
    [[nodiscard]] virtual std::optional<std::vector<contracts::ItemStack>> roll(
        const GameData&, RewardRandom&, const RewardContext&) const = 0;
};

namespace detail {
[[nodiscard]] bool enchant_reward(const GameData&, RewardRandom&, contracts::ItemStack&, std::int32_t,
                                  std::span<const GameData::TableEnchantment>);
} // namespace detail
} // namespace circuit::gameplay
