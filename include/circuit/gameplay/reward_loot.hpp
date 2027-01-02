// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/command_storage.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/random_sequence.hpp>
#include <cstddef>
#include <span>
#include <vector>

namespace circuit::auth { class Json; }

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
    // The name the scoreboard knows it by, and a player's identity.
    std::string_view holder{};
    contracts::PlayerKey player{};
    std::int32_t size{};
    bool sheared{}, burning{}, baby{}, open_water{}, captain{}, smelts_loot{};
};

// What copied data can come from: an entity of the roll or the block.
enum class RewardSource : std::uint8_t { subject, attacker, direct, killer, block };

// Questions about the world beyond the fields of a RewardContext. A caller
// leaves out what it cannot answer. A table which asks for it then has no
// result, so that no wrong stack is made.
struct RewardQueries {
    // No value: the holder has none, or there is no such objective.
    std::function<std::optional<std::int32_t>(std::string_view holder, std::string_view objective)> score{};
    std::function<contracts::StorageValue(std::string_view id)> storage{};
    // The data the data command shows.
    std::function<std::optional<contracts::StorageValue>(RewardSource)> data{};
    // The components a block entity gives the item it drops, and the custom
    // name (a patch with at most that component) of an entity or a block.
    std::function<std::optional<contracts::ComponentPatch>(RewardSource)> components{}, name{};
    // An item text with its selectors, scores and data paths replaced, as the
    // entity of the roll sees it. Both are network forms.
    std::function<std::optional<std::vector<std::byte>>(RewardSource, std::span<const std::byte>)> text{};
    // An entity predicate of a pack about one entity of the roll, and a
    // location predicate about a block at an offset from the roll's place.
    // No value: the caller cannot tell.
    std::function<std::optional<bool>(RewardSource, const auth::Json&)> entity{};
    std::function<std::optional<bool>(contracts::BlockPos offset, const auth::Json&)> location{};
};
struct RewardBlock {
    std::string_view id{};
    std::vector<std::pair<std::string, std::string>> state{};
    bool entity{}; // has a block entity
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
    // A failed roll can still open an empty inventory. Discard any charts
    // provisionally created by that roll before committing the inventory.
    std::function<void()> discard_treasure_maps{};
    const RewardBlock* block{};
    const contracts::ItemStack* tool{};
    // The level and the state an enchantment effect tests.
    std::optional<std::int32_t> enchantment_level{};
    std::optional<bool> enchantment_active{};
    RewardQueries queries{};
    // Only block drops have an explosion radius and a position draw even
    // for a count of zero.
    float explosion_radius{};
    bool block_drop{};
    bool by_entity{}; // Breaker present, even when we do not know its type.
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

// A function or a list of functions for one stack (an item modifier). The
// result is empty when nothing is left, and its count is within the stack's
// limit. No value: a part of it is not supported here.
class ItemModifier {
public:
    virtual ~ItemModifier() = default;
    [[nodiscard]] virtual std::optional<contracts::ItemStack> apply(
        const GameData&, RewardRandom&, const RewardContext&, const contracts::ItemStack&) const = 0;
};

// A condition of a pack, or a list of which all have to hold. No value: a part
// of it has no answer here.
class RewardPredicate {
public:
    virtual ~RewardPredicate() = default;
    [[nodiscard]] virtual std::optional<bool> test(const GameData&, RewardRandom&, const RewardContext&) const = 0;
};

namespace detail {
[[nodiscard]] bool enchant_reward(const GameData&, RewardRandom&, contracts::ItemStack&, std::int32_t,
                                  std::span<const GameData::TableEnchantment>);
} // namespace detail
} // namespace circuit::gameplay
