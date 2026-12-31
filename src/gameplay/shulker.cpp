// SPDX-License-Identifier: AGPL-3.0-only
#include "explorer_chart.hpp"
// Shulker boxes as both official servers run them (shulker_boxes;
// client/shulker; minecraft.wiki "Shulker Box"):
// - 27 slots that take everything but shulker boxes, from players' windows
//   and from hoppers, droppers and crafters; hoppers below take from them,
//   comparators read them.
// - A box opens only when its lid can rise: nothing collides with the half
//   block beyond its front (a stone or a hopper there keeps it shut). Its
//   viewers are counted, each change queuing its lid's block event with the
//   count; nothing rechecks them.
// - Broken, by a player, a piston or an explosion, a box drops one item of
//   itself that keeps its contents (the container component) and its name;
//   placed, such an item gives them back.
#include "internal.hpp"
#include <circuit/gameplay/bonus_chest.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <algorithm>
#include <array>
#include <iterator>

namespace circuit::gameplay::detail {
namespace {
const auto& names = blocks::shulker_box_names;

const std::array<std::uint16_t, 17>& box_items() {
    static const auto ids = [] {
        std::array<std::uint16_t, 17> out{};
        for (std::size_t k = 0; k < names.size(); ++k) out[k] = items::by_name(std::string("minecraft:") + std::string(names[k])).value_or(0);
        return out;
    }();
    return ids;
}
} // namespace

std::optional<std::uint8_t> shulker_box_color(std::uint16_t item) {
    const auto& ids = box_items();
    const auto it = std::ranges::find(ids, item);
    if (item == 0 || it == ids.end()) return std::nullopt;
    return static_cast<std::uint8_t>(it - ids.begin());
}

bool is_shulker_box_item(std::uint16_t item) { return shulker_box_color(item).has_value(); }

ItemStack shulker_box_item(RuleContext& ctx, BlockPos pos, BlockState s, std::vector<ItemStack>& spilled) {
    ItemStack box{box_items()[s.variant() % names.size()], 1};
    const auto* be = ctx.peek_block_entity(pos);
    const auto* data = ctx.data();
    if (!be || !data || !data->with_container) return box;
    // Its name and other components, and its contents.
    LootCharts charts;
    RewardContext env;
    if (be->loot) charts.bind(env, ctx, pos);
    const auto loot = be->loot ? bonus_contents(data, be->loot, be->slots.size(), &env) : std::vector<ItemStack>{};
    const auto& contents = be->loot ? loot : be->slots;
    if (const auto patch = data->with_container(be->components, contents)) box.components = *patch;
    else {
        box.components = be->components;
        std::ranges::copy_if(contents, std::back_inserter(spilled), [](const ItemStack& st) { return !st.empty(); });
    }
    // The contents leave the box either way, and with them its charts.
    charts.publish(ctx);
    return box;
}

bool shulker_keeps_contents(RuleContext& ctx) {
    const auto* data = ctx.data();
    return data && data->with_container;
}

bool has_block_payload(const contracts::ComponentPatch& patch) noexcept {
    if (patch.empty()) return false;
    const auto id = patch.protocol() == 769 ? 49 : 51;
    return std::ranges::any_of(patch.added(), [id](const auto& component) { return component.type == id; });
}

// Finish both projections before committing the placement. A command can
// supply more slots than fit in the destination, including leading gaps.
std::optional<ContainerContents> prepare_container(RuleContext& ctx, const ItemStack& item, BlockType kind) {
    const auto* data = ctx.data();
    const bool legacy = ctx.bundle().rules->id != contracts::portal_rules;
    if (!data || !data->container_of || !data->with_container) return std::nullopt;
    auto slots = data->container_of(item.components);
    if (!slots) {
        if (!legacy) return std::nullopt;
        slots.emplace();
    }
    const auto capacity = container_size(kind);
    if (slots->size() > capacity) {
        if (!legacy && !std::ranges::all_of(slots->begin() + capacity, slots->end(), &ItemStack::empty))
            return std::nullopt;
        slots->resize(capacity);
    }
    auto rest = data->with_container(item.components, {});
    if (!legacy) {
        if (!rest) return std::nullopt;
        if (data->placed_container) rest = data->placed_container(*rest);
        if (!rest || has_block_payload(*rest)) return std::nullopt;
    }
    return ContainerContents{std::move(*slots), std::move(rest).value_or(contracts::ComponentPatch{})};
}

// What a block entity without an inventory keeps of its item. A campfire
// takes the food, which is done at once (clicking_contents). Hives, sensors
// and others with records of their own forget what these do not hold.
void keep_components(RuleContext& ctx, BlockPos pos, const ItemStack& item) {
    auto* be = ctx.block_entity(pos);
    if (!be || be->kind != BlockType::other || !be->saved.empty()) return;
    const auto* data = ctx.data();
    if (be->campfire) {
        if (!data || !data->container_of) return;
        const auto food = data->container_of(item.components);
        if (!food) return;
        for (std::size_t i = 0; i < std::min(food->size(), be->slots.size()); ++i) be->slots[i] = (*food)[i];
        return;
    }
    if (be->bound_inventory() && !be->jukebox_ticks) return;
    const auto state_type = item.components.protocol() == 769 ? 63 : 67;
    std::vector<contracts::ComponentPatch::Added> added;
    for (const auto& field : item.components.added()) if (field.type != state_type) added.push_back(field);
    const auto removed = item.components.removed();
    be->components = contracts::ComponentPatch::make(item.components.protocol(), std::move(added), {removed.begin(), removed.end()},
                                                     item.components.typed());
}

void fill_container(RuleContext& ctx, BlockPos pos, const ContainerContents& contents) {
    auto* be = ctx.block_entity(pos);
    if (!be) return;
    std::ranges::copy(contents.slots, be->slots.begin());
    be->components = contents.components;
    container_changed(ctx, pos);
}

bool lid_can_rise(RuleContext& ctx, BlockPos pos, BlockState s) {
    // Viewed, its lid is up already.
    if (const auto* be = ctx.peek_block_entity(pos); be && !be->viewers.empty()) return true;
    // The half block beyond its front, shrunk by a millionth, against the
    // collision boxes of the block there.
    const auto front = s.facing();
    const auto o = contracts::offset(front);
    constexpr double e = 1.0e-6;
    const auto span = [&](int d, std::int32_t at) {
        return d > 0 ? std::pair{at + 1.0 + e, at + 1.5 - e} : d < 0 ? std::pair{at - 0.5 + e, at - e} : std::pair{at + e, at + 1.0 - e};
    };
    const auto [x0, x1] = span(o.dx, pos.x);
    const auto [y0, y1] = span(o.dy, pos.y);
    const auto [z0, z1] = span(o.dz, pos.z);
    const auto there = pos.relative(front);
    const auto state = physics::registry_state_of(ctx.block(there));
    if (!state) return true;
    for (const auto& b : registry::collision_boxes(*state, ctx.bundle().schema.content_release))
        if (there.x + b.min_x < x1 && there.x + b.max_x > x0 && there.y + b.min_y < y1 && there.y + b.max_y > y0 && there.z + b.min_z < z1
            && there.z + b.max_z > z0)
            return false;
    return true;
}

} // namespace circuit::gameplay::detail
