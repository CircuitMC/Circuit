// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_node.hpp"
#include "../server/server_data.hpp"
#include <circuit/protocol/content.hpp>
#include <circuit/protocol/nbt.hpp>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Answers to command suggestion requests (`/gamemode `, `/give @s sto`). The
// recorded command tree says which arguments may follow; the lists come from
// the data packs, the registries and the names a session can see.
namespace circuit::view {

// Names that change while the server runs.
enum class NameList : std::uint8_t {
    players, objectives, triggers, unprimed, teams, bossbars, storages, sequences, scheduled, entity_tags,
    operators, listed, unlisted, banned, addresses, enabled_packs, available_packs,
};

struct SuggestionSource {
    const contracts::VersionBundle& bundle;
    const protocol::ContentTables* tables{};
    const server::ServerData* data{};
    // `subject` is the score holder of `unprimed` and the selector of
    // `entity_tags`; empty for the other lists.
    std::function<std::vector<std::string>(NameList, std::string_view subject)> names;
    // The tree of the caller's level, when it is not the whole one.
    std::span<const menu_detail::Node> permitted{};
    bool selectors{true};
};

struct Suggestion {
    std::string text;
    std::string tooltip{}; // a translation key, or nothing
    auto operator<=>(const Suggestion&) const = default;
};

struct Suggestions {
    // The part of the request every suggestion replaces, in UTF-16 units.
    std::int32_t start{}, length{};
    std::vector<Suggestion> matches{};
};

// Official servers send no more than this many.
inline constexpr std::size_t max_suggestions = 1000;

[[nodiscard]] Suggestions suggest(std::span<const menu_detail::Node> tree, std::string_view text, const SuggestionSource&);

} // namespace circuit::view
