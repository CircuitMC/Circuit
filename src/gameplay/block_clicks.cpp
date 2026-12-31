// SPDX-License-Identifier: AGPL-3.0-only
#include "block_clicks.hpp"
#include "container_use.hpp"
#include "criteria.hpp"
#include <circuit/gameplay/rng.hpp>
#include "growth.hpp"
#include "sensor.hpp"
#include <circuit/gameplay/vibration.hpp>
#include <circuit/gameplay/survival.hpp>
#include <algorithm>
#include <array>

namespace circuit::gameplay::detail::clicks {
using growth::name_of;
using growth::value_of;
using growth::with;

std::optional<Plan> pick(RuleContext& ctx, const contracts::PlayerUse& use, const ItemStack& held, BlockState clicked) {
    if (!clicked.is(BlockType::other)) return {};
    const auto n = name_of(clicked);
    const bool vines = (n == "cave_vines" || n == "cave_vines_plant") && value_of(clicked, "berries") == "true";
    const int age = n == "sweet_berry_bush" ? std::stoi(value_of(clicked, "age")) : 0;
    if (!vines && (age < 2 || (age < 3 && held.item == items::bone_meal && !held.empty()))) return {};
    if (!(use.reach & 1)) return std::unexpected(contracts::ErrorCode::out_of_reach);
    return [&ctx, pos = use.pos, actor = use.player, clicked, vines, age] {
        const auto item = items::by_name(vines ? "minecraft:glow_berries" : "minecraft:sweet_berries");
        const int count = vines ? 1 : 1 + ctx.random_int(2) + (age == 3);
        if (item) pop_resource(ctx, pos, ItemStack{*item, count});
        set_block(ctx, pos, vines ? with(clicked, "berries", "false") : with(clicked, "age", "1"));
        play_block_sound(ctx, pos, contracts::SoundEvent::berries_pick, clicked, free_pitch(ctx, pos, 0.8f, 1.2f));
        vibration::block(ctx, vibration::Event::block_change, pos, actor);
    };
}

std::optional<Plan> trim(RuleContext& ctx, const contracts::PlayerUse& use, BlockState clicked) {
    if (!clicked.is(BlockType::other)) return {};
    const auto n = name_of(clicked);
    if ((n != "kelp" && n != "cave_vines" && n != "twisting_vines" && n != "weeping_vines") || value_of(clicked, "age") == "25") return {};
    if (!(use.reach & 1)) return std::unexpected(contracts::ErrorCode::out_of_reach);
    return [&ctx, use, clicked] {
        set_block(ctx, use.pos, with(clicked, "age", "25"));
        play_block_sound(ctx, use.pos, contracts::SoundEvent::plant_crop, clicked, 1.0f, use.player);
        if (!use.survival || use.spared) return;
        auto& inv = ctx.player(use.player);
        if (use.wear_stream && spares_durability(inv.slots[use.slot], ctx.data(), *use.wear_stream)) return;
        criteria::wear_slot(ctx, inv, use.slot);
    };
}

namespace {
// The component lodestone_tracker as the protocol writes it: the place, its
// level by name and its packed position, and that it is still looked after.
contracts::ComponentPatch pointing(const contracts::ComponentPatch& patch, std::int32_t schema, contracts::DimensionId level, BlockPos to) {
    const std::uint16_t type = schema == 769 ? 54 : 58;
    std::vector<std::byte> value{std::byte{1}};
    const auto name = contracts::dimension_name(level);
    value.push_back(static_cast<std::byte>(name.size()));
    for (const char c : name) value.push_back(static_cast<std::byte>(c));
    const auto part = [](std::int32_t v, int bits) { return static_cast<std::uint64_t>(static_cast<std::int64_t>(v)) & ((std::uint64_t{1} << bits) - 1); };
    const auto packed = part(to.x, 26) << 38 | part(to.z, 26) << 12 | part(to.y, 12);
    for (int shift = 56; shift >= 0; shift -= 8) value.push_back(static_cast<std::byte>(packed >> shift));
    value.push_back(std::byte{1});
    std::vector<contracts::ComponentPatch::Added> added(patch.added().begin(), patch.added().end());
    std::erase_if(added, [&](const auto& a) { return a.type == type; });
    added.insert(std::ranges::upper_bound(added, type, {}, &contracts::ComponentPatch::Added::type), {type, std::move(value)});
    std::vector<std::uint16_t> removed(patch.removed().begin(), patch.removed().end());
    std::erase(removed, type);
    return contracts::ComponentPatch::make(schema, std::move(added), std::move(removed), patch.typed());
}
} // namespace

std::optional<Plan> lock_compass(RuleContext& ctx, const contracts::PlayerUse& use, const ItemStack& held, BlockState clicked,
                                 contracts::Vec3 eyes, std::uint64_t admission) {
    static const auto compass = items::by_name("minecraft:compass");
    const auto schema = ctx.bundle().schema.component_schema;
    if (held.empty() || !compass || held.item != *compass || !clicked.is(BlockType::other) || name_of(clicked) != "lodestone" ||
        (schema != 769 && schema != 772)) return {};
    if (!(use.reach & 1)) return std::unexpected(contracts::ErrorCode::out_of_reach);
    return [&ctx, use, eyes, admission, schema, clicked] {
        play_block_sound(ctx, use.pos, contracts::SoundEvent::compass_lock, clicked);
        auto& inv = ctx.player(use.player);
        auto& slot = inv.slots[use.slot];
        auto one = slot;
        one.count = 1;
        one.components = pointing(slot.components, schema, ctx.dimension(), use.pos);
        if (use.survival && slot.count == 1) {
            slot = std::move(one);
            record_slot(ctx, inv, use.slot);
            return;
        }
        if (use.survival) {
            --slot.count;
            record_slot(ctx, inv, use.slot);
        }
        const auto selected = static_cast<std::uint8_t>(contracts::hotbar_first + (inv.avatar ? inv.avatar->held : 0));
        auto left = add_to_player(ctx, inv, std::move(one), selected);
        if (left.empty() || !inv.avatar) return;
        const auto seed = Rng::derive_seed({ctx.now(), admission, use.player.hi, use.player.lo});
        drop_from_hand(ctx, eyes, inv.avatar->yaw, inv.avatar->pitch, seed, std::move(left));
    };
}

bool sealed(BlockState s) {
    return s.is(BlockType::repeater) || s.is(BlockType::comparator) || s.is(BlockType::daylight_detector) || s.is(BlockType::redstone_wire);
}

bool tops_note_block(const contracts::PlayerUse& use, const ItemStack& held, BlockState clicked) {
    if (!clicked.is(BlockType::note_block) || use.face != Direction::up || held.empty()) return false;
    const auto* item = items::info(held.item);
    return item && (item->name.ends_with("_head") || item->name.ends_with("_skull"));
}

bool test_window(BlockState s) {
    if (!s.is(BlockType::other)) return false;
    const auto n = name_of(s);
    return n == "test_block" || n == "test_instance_block";
}
BlockState matched_door(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (!s.is(BlockType::door)) return s;
    const auto at = pos.relative(upper_half(s) ? Direction::down : Direction::up);
    if (!ctx.world().contains_y(at.y)) return s;
    const auto other = ctx.block(at);
    if (!other.is(BlockType::door) || upper_half(other) == upper_half(s)) return s;
    return s.with_variant(other.variant()).with_facing(other.facing()).with_level(static_cast<std::uint8_t>((s.level() & 1) | (other.level() & 2)))
        .with_flag(other.flag()).with_extra(other.extra());
}

void join_neighbors(RuleContext& ctx, BlockPos pos) {
    const auto s = ctx.block(pos);
    const auto n = s.is(BlockType::other) ? name_of(s) : std::string_view{};
    static constexpr std::array<std::string_view, 16> lookers{
        "dirt_path", "cactus", "sugar_cane", "chorus_flower", "chorus_plant", "kelp", "kelp_plant", "cave_vines", "cave_vines_plant", "weeping_vines",
        "weeping_vines_plant", "twisting_vines", "twisting_vines_plant", "big_dripleaf_stem", "pale_hanging_moss", "pointed_dripstone"};
    const bool carpet = n == "pale_moss_carpet" && !ctx.block(pos.relative(Direction::down)).is_air();
    if (!s.is(BlockType::note_block) && !is_connector(s) && !is_farmland(s) && !growth::bamboo_stalk(s) && !carpet &&
        std::ranges::find(lookers, n) == lookers.end()) return;
    for (const auto d : {Direction::west, Direction::east, Direction::north, Direction::south, Direction::down, Direction::up}) {
        if (ctx.block(pos).type() != s.type()) return;
        on_shape_changed(ctx, pos, pos.relative(d));
    }
}
} // namespace circuit::gameplay::detail::clicks
