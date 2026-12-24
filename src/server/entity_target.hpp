// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/entity/uuid.hpp>
#include <cstddef>
#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace circuit::gameplay { struct Entity; struct ItemRotation; class Scoreboard; }
namespace circuit::protocol { class ContentTables; }
namespace circuit::runtime { class Engine; }

namespace circuit::server {
struct CommandPlayer;

// Runtime ids can be reassigned on reload. Verify the UUID when
// resolving one of these references and never carry it across ticks.
struct EntityTarget {
    contracts::DimensionId dimension;
    contracts::EntityId id;
    entity::Uuid uuid;
    bool operator==(const EntityTarget&) const = default;
};

enum class EntityTargetError { not_applicable, invalid, too_many, unavailable };

// Compile the same selector syntax without reading any world state.
[[nodiscard]] std::expected<void, EntityTargetError> validate_entity_target(
    std::string_view token, const protocol::ContentTables&, bool multiple = false, bool execution = false, bool combined = false);

// Commands distinguish a bound actor from the execution point. A self
// selector never falls back to the connected operator or a world scan.
struct ActorSelection {
    std::optional<EntityTarget> self{};
    const gameplay::Scoreboard* scores{};
    std::size_t* remaining{};
};

[[nodiscard]] inline bool self_selector(std::string_view token) {
    return token == "@s" || token.starts_with("@s[");
}
[[nodiscard]] std::optional<entity::Uuid> command_uuid(std::string_view token);
[[nodiscard]] std::optional<gameplay::ItemRotation> command_rotation(const gameplay::Entity&);
[[nodiscard]] std::expected<bool, EntityTargetError> match_player_self(
    std::string_view token, const protocol::ContentTables&, const CommandPlayer& player,
    contracts::DimensionId source, contracts::Vec3 origin, const gameplay::Scoreboard* scores);

// Accept a UUID or a typed, non-player @e or @n selector. Pass a null
// engine while a command prefix or unpublished movement is outstanding.
// Only not_applicable permits the command's normal player lookup.
[[nodiscard]] std::expected<std::vector<EntityTarget>, EntityTargetError> match_entity_targets(
    std::string_view token, const protocol::ContentTables&, const runtime::Engine*,
    contracts::DimensionId source, contracts::Vec3 origin, bool multiple = false,
    const ActorSelection* execution = nullptr);

// Joint sorting and limiting for commands which can act on both kinds.
// A zero runtime id identifies a player from the supplied roster.
[[nodiscard]] std::expected<std::vector<EntityTarget>, EntityTargetError> match_actor_group(
    std::string_view token, const protocol::ContentTables&, const runtime::Engine&,
    contracts::DimensionId source, contracts::Vec3 origin, std::span<const CommandPlayer> players,
    const ActorSelection& execution);

// Count a typed selector or UUID without materializing or sorting all
// matches. A UUID can also refer to a player in the authorized roster.
[[nodiscard]] std::expected<std::size_t, EntityTargetError> count_entity_targets(
    std::string_view token, const protocol::ContentTables&, const runtime::Engine&,
    contracts::DimensionId source, contracts::Vec3 origin, std::span<const CommandPlayer>,
    std::size_t& remaining);

[[nodiscard]] std::string_view command_entity_type(const gameplay::Entity&, int protocol);

} // namespace circuit::server
