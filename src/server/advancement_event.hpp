// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "recipe_book.hpp"
#include <circuit/gameplay/effects.hpp>
#include <functional>
#include <string>
#include <vector>

namespace circuit::server::advancement {

// These facts borrow the authoritative inputs of one event. In particular,
// equipment is the equipment at the event, before any following consumption.
struct Location {
    contracts::Vec3 position{};
    std::string_view dimension{}, biome{}, block{}, fluid{};
    std::map<std::string, std::string, std::less<>> state{};
    std::vector<std::string> structures{}, unresolved_structures{};
    bool structures_known{};
    std::optional<bool> smokey{}, can_see_sky{};
    std::optional<int> light{};
};
struct Entity {
    std::string_view type{}, variant{};
    const Location* location{};
    const Location* standing_on{};
    std::map<std::string_view, bool> flags{};
    std::map<std::string_view, contracts::ItemStack> equipment{};
    std::span<const gameplay::effects::Effect> effects{};
    const Entity* vehicle{};
    const Entity* passenger{};
    const Entity* looking_at{};
    std::optional<int> fires{}; // blocks a lightning bolt set on fire
};
struct Damage {
    double dealt{}, taken{};
    bool blocked{};
    std::string_view type{};
    const Entity* direct{};
    const Entity* source{};
};
struct Event {
    std::string_view trigger;
    const data::DataPacks* packs{};
    const Entity* player{};
    const Location* location{};
    const Location* start{};
    // A lookup never acquires a chunk ticket. Missing neighbours cannot
    // establish either a positive predicate or its negation.
    std::function<std::optional<Location>(contracts::BlockPos)> lookup{};
    std::map<std::string_view, const Entity*> actors{};
    std::map<std::string_view, contracts::ItemStack> items{};
    std::map<std::string_view, std::string_view> ids{};
    std::map<std::string_view, double> numbers{};
    const Damage* damage{};
    std::span<const contracts::ItemStack> inventory{}, ingredients{};
    std::span<const Entity> victims{};
    std::optional<std::span<const Entity>> bystanders{};
    std::span<const gameplay::effects::Effect> effects{};
    // The active data pack supplies tag membership and component-specific
    // tests which need registries outside this predicate interpreter.
    std::function<std::optional<bool>(const contracts::ItemStack&, std::string_view, const auth::Json&, bool)> component{};
};

[[nodiscard]] bool matches(const auth::Json& conditions, const Event&);
[[nodiscard]] std::vector<CriterionRef> eligible(const RecipeBook&, const PlayerBook&, const Event&);
} // namespace circuit::server::advancement
