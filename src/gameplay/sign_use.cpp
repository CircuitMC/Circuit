// SPDX-License-Identifier: AGPL-3.0-only
#include "sign_use.hpp"
#include "sensor.hpp"
#include "cake.hpp"
#include "internal.hpp"
#include <circuit/contracts/sign_event.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/wool.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail::signs {
namespace {
using contracts::ErrorCode;
using contracts::TraceKind;
using contracts::sign_event::Action;
using contracts::sign_event::payload;

bool front_face(BlockState state, BlockPos pos, Vec3 feet) {
    const double x = feet.x - pos.x - .5, z = feet.z - pos.z - .5;
    for (const auto& [key, value] : registry::properties(state.registry_state())) {
        if (key == "facing") {
            const double depth = hanging_sign(state) ? 0 : 7. / 16;
            const double normal = value == "east" ? x : value == "west" ? -x : value == "north" ? -z : z;
            return normal >= -depth;
        }
        if (key == "rotation") {
            const int turn = std::stoi(std::string(value));
            const auto yaw = turn * std::numbers::pi / 8.;
            return z * std::cos(yaw) - x * std::sin(yaw) >= -1e-12;
        }
    }
    return true;
}

void open(RuleContext& ctx, BlockPos pos, BlockState state, contracts::PlayerKey actor, bool front) {
    auto& record = ctx.block_entity(pos)->sign;
    auto next = *record;
    next.editor = actor;
    record = SignRecord(std::move(next));
    ctx.record(TraceKind::sign_open, pos, payload(state.raw(), front), actor.hi, actor.lo);
}

bool can_apply(const SignSide& side) {
    return std::ranges::any_of(side.lines, [](const auto& line) { return !line.empty(); });
}
} // namespace

void create(RuleContext& ctx, BlockPos pos) {
    ctx.create_block_entity(pos, BlockType::other);
    ctx.block_entity(pos)->sign = SignRecord(SignText{.hanging = hanging_sign(ctx.block(pos))});
}

void placed(RuleContext& ctx, BlockPos pos, BlockState state, const contracts::PlayerUse& use) {
    const auto* be = ctx.peek_block_entity(pos);
    if (!be || !be->sign || ctx.block(pos) != state) return;
    ctx.record(TraceKind::sign_action, pos, payload(state.raw(), Action::place), use.player.hi, use.player.lo);
    open(ctx, pos, state, use.player, true);
}

void tick(RuleContext& ctx, BlockPos pos) {
    const auto* be = ctx.peek_block_entity(pos);
    if (!be || !be->sign || be->sign->editor == contracts::PlayerKey{}) return;
    const auto editor = be->sign->editor;
    const auto* inv = ctx.peek_player(editor);
    if (inv && inv->avatar && inv->avatar->dimension == ctx.dimension() && ctx.presence_of(editor)) {
        const auto& a = *inv->avatar;
        const auto pose = a.sleeping_at ? player::Stance{2} : ctx.player_pose(editor);
        const double eye = player::tall(pose == 2 ? .2f : pose == 3 || pose == 4 ? .4f : pose == 5 ? 1.27f : 1.62f, pose);
        const auto axis = [](double x, int i) { return std::max(0., std::abs(x - i - .5) - .5); };
        const double dx = axis(a.position.x, pos.x), dy = axis(a.position.y + eye, pos.y), dz = axis(a.position.z, pos.z);
        const double reach = a.game_mode == 1 ? 9. : 8.5;
        if (dx * dx + dy * dy + dz * dz <= reach * reach) return;
    }
    auto released = *be->sign;
    released.editor = {};
    ctx.block_entity(pos)->sign = SignRecord(std::move(released));
}

Plan submit(RuleContext& ctx, const contracts::PlayerSignUpdate& edit) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !edit.valid() || !in_world(ctx.world(), edit.pos))
        return std::unexpected(ErrorCode::invalid_argument);
    if (!ctx.chunk_generation(contracts::chunk_of(edit.pos))) return std::unexpected(ErrorCode::unloaded_chunk);
    const auto* inv = ctx.peek_player(edit.player);
    const auto state = ctx.block(edit.pos);
    const auto* be = ctx.peek_block_entity(edit.pos);
    if (!inv || !inv->avatar || inv->avatar->dimension != ctx.dimension() || !ctx.presence_of(edit.player) ||
        !is_sign(state) || !be || !be->sign || be->sign->waxed || be->sign->editor != edit.player)
        return std::unexpected(ErrorCode::not_usable);
    auto next = *be->sign;
    auto& side = edit.front ? next.front : next.back;
    for (std::size_t i = 0; i < edit.lines.size(); ++i) side.lines[i] = plain_sign_line(edit.lines[i]);
    next.editor = {};
    return [&ctx, pos = edit.pos, front = edit.front, actor = edit.player, state, sign = SignRecord(std::move(next))] {
        ctx.block_entity(pos)->sign = sign;
        ctx.record(TraceKind::sign_text, pos, payload(state.raw(), front), actor.hi, actor.lo);
    };
}

Plan interact(RuleContext& ctx, const contracts::PlayerUse& use, const PlayerInventory& inv, BlockState state) {
    if (!is_sign(state) || !(use.reach & 1) || !cake::active(ctx, use, inv) || inv.avatar->game_mode > 1)
        return std::unexpected(ErrorCode::not_usable);
    const auto* be = ctx.peek_block_entity(use.pos);
    if (!be || !be->sign) return std::unexpected(ErrorCode::unsupported);
    auto next = *be->sign;
    if (next.editor != contracts::PlayerKey{} && next.editor != use.player)
        return std::unexpected(ErrorCode::not_usable);
    const bool front = front_face(state, use.pos, inv.avatar->position);
    auto& side = front ? next.front : next.back;
    const auto& held = inv.slots[use.slot];
    const auto item = held.empty() || use.cooling ? std::uint16_t{} : held.item;
    std::optional<Action> action;
    if (next.waxed) action = Action::denied;
    else if (item == items::honeycomb) {
        action = Action::wax;
        next.waxed = true;
        next.editor = {};
    } else if (can_apply(side)) {
        if (const auto dye = wool::dye_color(item); dye && *dye != side.color) {
            side.color = *dye;
            action = Action::dye;
        } else if ((!side.glowing && item == items::glow_ink_sac) || (side.glowing && item == items::ink_sac)) {
            side.glowing = !side.glowing;
            action = side.glowing ? Action::glow : Action::clear;
        }
    }
    if (!action) return [&ctx, use, state, front] { open(ctx, use.pos, state, use.player, front); };
    return [&ctx, use, state, front, op = *action, sign = SignRecord(std::move(next))] {
        ctx.record(TraceKind::sign_action, use.pos, payload(state.raw(), op), use.player.hi, use.player.lo);
        if (op == Action::denied) return;
        vibration::block(ctx, vibration::Event::block_change, use.pos, use.player);
        ctx.block_entity(use.pos)->sign = sign;
        ctx.record(TraceKind::sign_text, use.pos, payload(state.raw(), front), use.player.hi, use.player.lo);
        if (use.survival) {
            auto& inventory = ctx.player(use.player);
            auto& stack = inventory.slots[use.slot];
            if (!--stack.count) stack = {};
            record_slot(ctx, inventory, use.slot);
        }
    };
}
} // namespace circuit::gameplay::detail::signs
