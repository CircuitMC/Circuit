// SPDX-License-Identifier: AGPL-3.0-only
#include "vessel_use.hpp"
#include "internal.hpp"
#include "statistics.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <algorithm>
#include <array>
#include <string>
#include <string_view>

namespace circuit::gameplay::detail {
namespace {
using contracts::VesselUse;
using Change = std::optional<VesselChange>;

bool water(RuleContext& ctx, const ItemStack& held) {
    if (const auto* data = ctx.data(); data && data->water_bottle) return data->water_bottle(held.components);
    const auto plain = water_bottle(ctx);
    return plain && plain->components == held.components;
}

Change change(RuleContext& ctx, std::string_view name, unsigned level, VesselUse action, ItemStack output) {
    const auto block = registry::find_block(ctx.bundle().schema.content_release, name);
    if (!block) return {};
    if (!level) return VesselChange{BlockState::registered(registry::block(*block).default_state), action, output};
    const std::array properties{registry::Property{"level", std::to_string(level)}};
    const auto state = registry::state_of(*block, properties);
    if (!state) return {};
    return VesselChange{BlockState::registered(*state), action, output};
}

unsigned fill_level(BlockState state) {
    for (const auto& [key, value] : registry::properties(state.registry_state()))
        if (key == "level" && value.size() == 1 && value[0] >= '1' && value[0] <= '3') return value[0] - '0';
    return 0;
}

Change wash(RuleContext& ctx, const ItemStack& held, unsigned level) {
    auto cleaned = held;
    auto action = VesselUse::wash_box;
    if (const auto color = shulker_box_color(held.item); color && *color) {
        cleaned.item = items::shulker_box;
        cleaned.count = 1;
    } else {
        const auto* data = ctx.data();
        const auto* info = items::info(held.item);
        if (!data || !info) return {};
        if (info->name.ends_with("_banner") && data->washed_banner) {
            auto result = data->washed_banner(held.components);
            if (!result) return {};
            cleaned.components = std::move(*result);
            cleaned.count = 1;
            action = VesselUse::wash_banner;
        } else {
            if (!std::ranges::binary_search(data->dyeable, held.item) || !data->dyed_color_of ||
                !data->dyed_color_of(held.components) || !data->with_component_from) return {};
            auto result = data->with_component_from(held.components, {}, "dyed_color");
            if (!result) return {};
            cleaned.components = std::move(*result);
            action = VesselUse::wash_dye;
        }
    }
    return change(ctx, level == 1 ? "cauldron" : "water_cauldron", level - 1, action, std::move(cleaned));
}
} // namespace

std::optional<VesselChange> bottled_mud(RuleContext& ctx, const ItemStack& held, BlockState state) {
    if (held.empty() || !state.is(BlockType::other) ||
        (held.item != items::potion && held.item != items::splash_potion && held.item != items::lingering_potion))
        return {};
    const auto block = registry::block_of(state.registry_state());
    if (!block) return {};
    const auto name = registry::game_name(*block);
    if ((name != "dirt" && name != "coarse_dirt" && name != "rooted_dirt") || !water(ctx, held)) return {};
    return change(ctx, "mud", 0, VesselUse::mud, {items::glass_bottle, 1});
}

std::optional<VesselChange> vessel_change(RuleContext& ctx, const contracts::PlayerUse& use, const ItemStack& held,
                                           BlockState state) {
    if (held.empty() || !state.is(BlockType::other)) return {};
    if (!is_cauldron(state)) return use.face == Direction::down ? std::nullopt : bottled_mud(ctx, held, state);
    if (use.sneaking) return {};
    const auto block = registry::block_of(state.registry_state());
    if (!block) return {};
    const auto name = registry::game_name(*block);
    using enum VesselUse;
    // Even a full cauldron accepts a matching bucket. Water above the rim
    // prevents lava and powder snow from entering it.
    if (held.item == items::water_bucket)
        return change(ctx, "water_cauldron", 3, pour_water, {items::bucket, 1});
    if (held.item == items::lava_bucket || held.item == items::powder_snow_bucket) {
        const auto above = use.pos.relative(Direction::up);
        if (ctx.world().contains_y(above.y) && holds_water_fluid(ctx.block(above))) return {};
        if (held.item == items::lava_bucket) return change(ctx, "lava_cauldron", 0, pour_lava, {items::bucket, 1});
        return change(ctx, "powder_snow_cauldron", 3, pour_snow, {items::bucket, 1});
    }
    const auto level = fill_level(state);
    if (held.item == items::bucket) {
        if (name == "lava_cauldron") return change(ctx, "cauldron", 0, take_lava, {items::lava_bucket, 1});
        if (level != 3) return {};
        if (name == "water_cauldron") return change(ctx, "cauldron", 0, take_water, {items::water_bucket, 1});
        if (name == "powder_snow_cauldron") return change(ctx, "cauldron", 0, take_snow, {items::powder_snow_bucket, 1});
        return {};
    }
    if (held.item == items::potion && (name == "cauldron" || name == "water_cauldron") && level < 3 && water(ctx, held))
        return change(ctx, "water_cauldron", level + 1, empty_bottle, {items::glass_bottle, 1});
    if (name != "water_cauldron" || !level) return {};
    if (held.item != items::glass_bottle) return wash(ctx, held, level);
    const auto bottle = water_bottle(ctx);
    if (!bottle) return {};
    return change(ctx, level == 1 ? "cauldron" : "water_cauldron", level - 1, fill_bottle, *bottle);
}

ItemStack exchange_vessel(RuleContext& ctx, PlayerInventory& inv, const contracts::PlayerUse& use, const VesselChange& change) {
    if (change.action == VesselUse::wash_dye) {
        inv.slots[use.slot] = change.output;
        record_slot(ctx, inv, use.slot);
        return {};
    }
    const auto selected = static_cast<std::uint8_t>(contracts::hotbar_first + inv.avatar->held);
    if (use.survival) {
        if (change.action == VesselUse::fill_bottle)
            statistics::item(ctx, inv, statistics::used, items::glass_bottle);
        return exchange_container(ctx, inv, use.slot, selected, change.output);
    }
    // Creative keeps the original banner or box and can collect multiple
    // copies. Bottles and buckets give only a missing output.
    const auto same = [&](const ItemStack& s) { return !s.empty() && s.same_kind(change.output); };
    if (change.action == VesselUse::wash_banner || change.action == VesselUse::wash_box ||
        std::ranges::none_of(std::span(inv.slots).subspan(9), same))
        (void)add_to_player(ctx, inv, change.output, selected);
    return {};
}

} // namespace circuit::gameplay::detail
