// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace circuit::gameplay {

// Transient observations of committed actions, retained across a frozen
// prefix until completion of that simulation tick. Nothing here grants a
// reward directly. The named result and its clock enter the normal log.
struct Criterion {
    // What a creature wears and holds, by slot name. A slot not listed is empty.
    using Gear = std::vector<std::pair<std::string_view, contracts::ItemStack>>;
    // An entity a condition reads by name, besides the one in `type`.
    struct Actor {
        std::string_view role{}; // the condition's field ("villager"); empty for a victim
        std::string_view type{};
        std::string_view variant{};
        std::optional<contracts::Vec3> position{};
        std::optional<bool> baby{};
        std::optional<std::uint16_t> fires{}; // blocks a lightning bolt set on fire
        std::optional<Gear> gear{};
        bool operator==(const Actor&) const = default;
    };
    struct Start {
        contracts::DimensionId dimension{contracts::DimensionId::overworld};
        contracts::Vec3 position{};
        bool operator==(const Start&) const = default;
    };
    // Views refer only to literals or entries of the static type table.
    std::string_view trigger;
    std::string_view type{};
    std::optional<contracts::BlockPos> at{};
    contracts::ItemStack stack{};
    contracts::PlayerKey player{};
    contracts::DimensionId dimension{contracts::DimensionId::overworld};
    std::optional<contracts::Vec3> target{};
    std::optional<bool> baby{};
    std::string_view variant{};
    std::string_view direct{};
    std::string_view damage{};
    std::optional<float> dealt{}, taken{};
    bool blocked{};
    contracts::ItemStack weapon{};
    std::string id{};
    std::vector<contracts::ItemStack> ingredients{};
    std::optional<std::int32_t> value{};
    std::optional<std::uint32_t> block_state{};
    // An arrow's victims are those it killed so far.
    std::vector<Actor> actors{}, victims{};
    // Creatures of which one has to fit the `bystander` condition.
    std::vector<Actor> bystanders{};
    // Numeric conditions by name ("signal_strength").
    std::vector<std::pair<std::string_view, double>> numbers{};
    std::optional<Start> start{};
    std::optional<Gear> gear{}; // of the entity in `type`
    bool operator==(const Criterion&) const = default;
};

} // namespace circuit::gameplay
