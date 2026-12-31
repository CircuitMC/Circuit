// SPDX-License-Identifier: AGPL-3.0-only
#include "path_cells.hpp"
#include "internal.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <vector>

namespace circuit::gameplay::detail {
namespace {
using enum PathMatter;

PathCell describe(std::uint32_t state, std::string_view release) {
    const auto block = registry::block_of(state);
    if (!block) return {};
    const auto name = registry::game_name(*block);
    const auto props = registry::properties(state);
    const auto is = [&](std::string_view key, std::string_view value) {
        return std::ranges::any_of(props, [&](const auto& p) { return p.first == key && p.second == value; });
    };
    double height = 0;
    for (const auto& box : registry::collision_boxes(state, release)) height = std::max(height, box.max_y);
    const auto top = static_cast<std::uint8_t>(std::min(16., std::round(height * 16)));

    if (name == "lava") return {lava, clear, fire, 0};
    if (name == "water" || name == "bubble_column" || name == "kelp" || name == "kelp_plant" || name == "seagrass" ||
        name == "tall_seagrass") return {water, clear, water, 0};
    if (name == "fire" || name == "soul_fire") return {fire, clear, fire, 0};
    if (name.ends_with("campfire") && is("lit", "true")) return {fire, fire, fire, top};
    if (name == "magma_block" || name == "lava_cauldron") return {solid, fire, fire, 16};
    if (name == "cactus") return {thorns, thorns, thorns, top};
    if (name == "sweet_berry_bush") return {thorns, clear, thorns, 0};
    if (name == "powder_snow") return {powder, powder, clear, 16};
    // A creature walks against honey instead of planning to climb it.
    if (name == "honey_block") return {honey, honey, clear, top};
    if (name.ends_with("rail") && is("waterlogged", "false")) return {rail, clear, clear, 0};
    // Doors, trapdoors and gates count by kind and state, not by the side
    // their leaf is on: a leaf across the way only stops the body.
    if (name.ends_with("_door")) {
        if (is("open", "true")) return {};
        return {name == "iron_door" ? iron_door : wooden_door, solid, clear, 16};
    }
    if (name.ends_with("trapdoor")) {
        const bool lies = is("open", "false") && is("half", "bottom");
        return {clear, solid, clear, lies ? top : std::uint8_t{16}};
    }
    // Thin things at a side or in the middle of the cell stop some bodies,
    // but no creature plans around them or climbs them.
    if (name == "ladder" || name == "scaffolding" || name == "cocoa" || name == "conduit" || name == "pointed_dripstone")
        return is("waterlogged", "true") ? PathCell{water, clear, water, 0} : PathCell{};
    if (height > 1.) return {tall, clear, clear, 16};
    if (top >= low_shape) return {solid, solid, clear, top};
    if (is("waterlogged", "true")) return {water, clear, water, top};
    return {clear, clear, clear, top};
}

struct Table {
    std::vector<PathCell> registered;
    // Modeled states by their raw value, open addressing.
    std::vector<std::pair<std::uint32_t, PathCell>> modeled;
    std::uint32_t shift{};

    static constexpr std::uint32_t empty = 0xffffffffu;

    explicit Table(std::string_view release) {
        registered.resize(registry::state_count() + 1);
        for (std::uint32_t state = 1; state < registered.size(); ++state) registered[state] = describe(state, release);
        std::size_t count = 0;
        for_each_modeled_state([&](BlockState) { ++count; });
        const auto size = std::bit_ceil(count * 2 + 2);
        modeled.assign(size, {empty, {}});
        shift = 32u - static_cast<std::uint32_t>(std::countr_zero(size));
        for_each_modeled_state([&](BlockState s) {
            const auto state = registry_equivalent(s);
            if (!state) return;
            auto i = slot(s.raw());
            while (modeled[i].first != empty) i = (i + 1) & (size - 1);
            modeled[i] = {s.raw(), registered[*state]};
        });
    }
    [[nodiscard]] std::size_t slot(std::uint32_t raw) const noexcept { return (raw * 2654435769u) >> shift; }
    [[nodiscard]] PathCell find(std::uint32_t raw) const noexcept {
        for (auto i = slot(raw);; i = (i + 1) & (modeled.size() - 1)) {
            if (modeled[i].first == raw) return modeled[i].second;
            if (modeled[i].first == empty) return {};
        }
    }
};
} // namespace

PathCell path_cell(BlockState s, const contracts::VersionBundle& bundle) noexcept {
    if (s.is_air()) return {};
    if (s.is_unloaded()) return {unloaded, unloaded, clear, 0};
    if (s == blocks::stone()) return {solid, solid, clear, 16};
    static const Table older("1.21.4"), newer("1.21.8");
    const auto& table = bundle.protocol == 769 ? older : newer;
    if (!s.is(BlockType::other)) return table.find(s.raw());
    const auto state = s.registry_state();
    return state < table.registered.size() ? table.registered[state] : PathCell{};
}

} // namespace circuit::gameplay::detail
