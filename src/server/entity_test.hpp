// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_target.hpp"
#include "entity_target.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/nbt.hpp>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace circuit::data { class DataPacks; }
namespace circuit::gameplay { struct GameData; }
namespace circuit::protocol { class ContentTables; }
namespace circuit::runtime { class Engine; }
namespace circuit::contracts { struct VersionBundle; }

// What a predicate of a data pack asks of an entity or a place of the settled
// world (minecraft.wiki "Predicate", "Entity predicate", "Location predicate").
namespace circuit::server {
class Wire;

struct PredicateWorld {
    using Field = std::optional<protocol::nbt::Tag>;
    const contracts::VersionBundle& bundle;
    const runtime::Engine& engine;
    const data::DataPacks& packs;
    const gameplay::GameData& game;
    const Wire& wire;
    std::span<const CommandPlayer> players{};
    const gameplay::Scoreboard* scores{};
    // The saved fields of a player, an entity or a block, one at a time.
    std::function<Field(contracts::PlayerKey, std::string_view)> read_player{};
    std::function<Field(const gameplay::Entity&, std::string_view)> read_entity{};
    std::function<Field(const gameplay::BlockEntity&, gameplay::BlockState, contracts::BlockPos, std::string_view)> read_block{};
    std::function<protocol::nbt::Tag(std::string_view)> read_storage{};
    std::int64_t day_time{};
    std::uint64_t draw{}; // starts the draws of one test
};

// Everything that sits on an entity, the driver first.
[[nodiscard]] std::vector<gameplay::BoatSeat> seats_of(const gameplay::Entity&);

// The entity a player looks at, up to about 100 blocks away.
[[nodiscard]] std::optional<gameplay::Entity> gaze(const runtime::Engine&, const contracts::VersionBundle&, contracts::DimensionId,
                                                   contracts::Vec3 eye, float yaw, float pitch, contracts::EntityId vehicle);

// Runs a predicate for an entity, or for a place alone. No value: this server
// cannot tell, which is neither a pass nor a failure.
[[nodiscard]] std::optional<bool> test_predicate(const gameplay::RewardPredicate&, const PredicateWorld&,
                                                 const std::optional<EntityTarget>& self, contracts::DimensionId, contracts::Vec3 origin);

// What 1.21.4 says about a predicate in a command whose type_specific names
// a kind that it does not know.
[[nodiscard]] std::optional<std::string> unknown_entity_data(const auth::Json& test, std::int32_t protocol);

// The reason why the text of an entity or a location predicate is broken.
[[nodiscard]] std::optional<std::string> broken_entity_test(const auth::Json&, const data::DataPacks&, std::int32_t protocol);
[[nodiscard]] std::optional<std::string> broken_location_test(const auth::Json&, const data::DataPacks&, std::int32_t protocol);
} // namespace circuit::server
