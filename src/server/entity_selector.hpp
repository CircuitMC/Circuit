// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_target.hpp"
#include "entity_target.hpp"
#include <circuit/protocol/nbt.hpp>
#include <functional>
#include <map>
#include <memory>
#include <string>

namespace circuit::data { class DataPacks; }
namespace circuit::server {
struct CommandSource;

// Entity arguments with every option of the two target versions. The module
// reads the syntax with the official diagnostics and matches players and
// entities together. The recordings are tests/fixtures/commands/selectors-*.
namespace selector {
struct Fault {
    std::string key;
    std::size_t offset{}; // bytes from the start of the token
    std::string detail{}, expected{}; // the translation's arguments
    bool whole{}; // reported at the start of the command, not of the token
};

struct Bounds {
    std::optional<double> low, high;
    [[nodiscard]] bool contains(double v) const { return (!low || v >= *low) && (!high || v <= *high); }
};
struct Named { std::string text; bool exclude{}; };
struct Advancement {
    std::string id;
    std::optional<bool> done;
    std::map<std::string, bool, std::less<>> criteria;
};
struct Data { protocol::nbt::Tag pattern; bool exclude{}; };

struct Selector {
    enum class Order : std::uint8_t { arbitrary, nearest, furthest, random };
    bool self{}, players{}; // @s; @p, @a and @r
    Order order{};
    std::optional<std::int32_t> limit;
    std::vector<Named> types, tags, names, teams, modes, predicates; // a type with '#' is a tag
    std::optional<double> x, y, z, dx, dy, dz;
    std::optional<Bounds> distance, pitch, yaw, level;
    std::vector<std::pair<std::string, Bounds>> scores;
    std::vector<Advancement> advancements;
    std::vector<Data> data;

    [[nodiscard]] bool single() const { return self || limit == 1; }
    [[nodiscard]] bool only_players() const;
    [[nodiscard]] bool boxed() const { return dx || dy || dz; }
    [[nodiscard]] bool local() const { return x || y || z || boxed() || distance; }
};

// Read one selector from the start of the text and report where it ends.
[[nodiscard]] std::expected<Selector, Fault> read(std::string_view text, const protocol::ContentTables&, std::size_t& end);
// The bytes a selector occupies, so a command can be split into words. An
// open bracket takes the rest of the text.
[[nodiscard]] std::size_t length(std::string_view text);
// A complete argument: a selector, a UUID (short groups are allowed) or a name.
[[nodiscard]] std::optional<Fault> check(std::string_view token, const protocol::ContentTables&, bool multiple, bool players = false);
[[nodiscard]] std::optional<entity::Uuid> loose_uuid(std::string_view token);

struct World {
    const protocol::ContentTables& tables;
    const runtime::Engine& engine;
    std::span<const CommandPlayer> players;
    const data::DataPacks* packs{};
    const gameplay::Scoreboard* scores{};
    std::uint64_t draw{}; // orders @r and sort=random
    std::function<std::optional<protocol::nbt::Tag>(contracts::PlayerKey, std::string_view)> read_player{};
    std::function<std::optional<protocol::nbt::Tag>(const gameplay::Entity&, std::string_view)> read_entity{};
    // Runs a named predicate for one entity at its own place. No value: it
    // has no answer. Without it only tests of the type are known.
    std::function<std::optional<bool>(std::string_view id, const EntityTarget&, contracts::Vec3)> approves{};
};

// What the saved form of one entity costs a selector, in visited entities.
inline constexpr std::size_t form_visits = 16;
// Matches in the selector's order. A player has the runtime id zero. An
// unavailable projection fails the whole selection; it is never a mismatch.
[[nodiscard]] std::expected<std::vector<EntityTarget>, EntityTargetError> match(
    const Selector&, const World&, contracts::DimensionId source, contracts::Vec3 origin,
    const std::optional<EntityTarget>& self, std::size_t& remaining);

// The name `name=` compares: the custom name or the English type name.
[[nodiscard]] std::optional<std::string> plain_name(const gameplay::Entity&, const protocol::ContentTables&, const data::DataPacks*);
// Whether a value holds everything a pattern names. Every element of a list
// pattern must occur in the list, in any order; an empty one needs an empty list.
[[nodiscard]] bool holds(const protocol::nbt::Tag& value, const protocol::nbt::Tag& pattern);
// Whether this kind never stores a field.
[[nodiscard]] bool foreign(std::string_view field, const gameplay::Entity&);
} // namespace selector
} // namespace circuit::server
