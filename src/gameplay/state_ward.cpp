// SPDX-License-Identifier: AGPL-3.0-only
#include "state_ward.hpp"
#include "entity_travel.hpp"
#include "world_operation.hpp"
#include <circuit/gameplay/entity_host.hpp>
#include <format>
#include <limits>
#include <ranges>

namespace circuit::gameplay {
using namespace contracts;

void RuleContext::note_touched(const Entity& now) { touched_->body(dimension(), now); }
void RuleContext::note_born(EntityId id) { touched_->birth(dimension(), id); }
void RuleContext::note_touched(PlayerKey key, const PlayerInventory* now) { touched_->player(key, now); }

StateWard::StateWard(RuleContext& ctx) : ctx_(ctx) {
    if (ctx.bundle().rules->id != portal_rules || ctx.touched_) return;
    open_ = true;
    ctx.touched_ = &touched_;
}

StateWard::~StateWard() {
    if (open_) ctx_.touched_ = nullptr;
}

std::optional<std::string> StateWard::fault() {
    const auto judge = [&](DimensionId level, const Entity& body) {
        bool column{};
        return saved_fault(body, {ctx_.bundle(), level, ctx_.now(), std::numeric_limits<std::uint64_t>::max()}, column);
    };
    const auto tell = [&](const Entity& body, std::string_view why) {
        return std::format("{} {} at {:.2f} {:.2f} {:.2f}: {}", entity_kind_name(body.kind), body.uuid.text(),
                           body.position.x, body.position.y, body.position.z, why);
    };
    // A state that was bad before must not keep commands from mending it.
    for (const auto& [at, before] : touched_.bodies_) {
        const CommandActorLevel scope(ctx_, at.first);
        const auto* now = ctx_.peek_entity(at.second);
        if (!now) continue;
        if (const auto why = judge(at.first, *now); why && !judge(at.first, before)) return tell(*now, *why);
    }
    for (const auto& [level, id] : touched_.births_) {
        const CommandActorLevel scope(ctx_, level);
        const auto* now = ctx_.peek_entity(id);
        if (!now) continue;
        if (const auto why = judge(level, *now)) return tell(*now, *why);
    }
    for (const auto& [key, before] : touched_.players_) {
        const auto* now = ctx_.peek_player(key);
        if (!now) continue;
        if (const auto why = player_fault(*now, ctx_.bundle()); why && !(before && player_fault(*before, ctx_.bundle())))
            return std::format("player {}: {}", entity::Uuid{key.hi, key.lo}.text(), *why);
    }
    return {};
}

void StateWard::undo() {
    ctx_.touched_ = nullptr;
    for (const auto& [level, id] : touched_.births_ | std::views::reverse) {
        const CommandActorLevel scope(ctx_, level);
        if (ctx_.peek_entity(id)) ctx_.remove_entity(id);
    }
    // The removals above and those of the command itself can have touched
    // more bodies. All links are cut first and then tied as they were.
    const auto each = [&](auto&& act) {
        for (const auto& [at, before] : touched_.bodies_) {
            const CommandActorLevel scope(ctx_, at.first);
            if (ctx_.peek_entity(at.second)) act(at.second, before);
        }
    };
    each([&](EntityId id, const Entity&) {
        for (const auto rider : detail::travel::riders(*ctx_.peek_entity(id))) ctx_.bind_vehicle(rider, {});
    });
    each([&](EntityId id, const Entity& before) {
        if (ctx_.peek_entity(id)->position != before.position && ctx_.chunk_generation(chunk_of(block_of(before.position))))
            ctx_.relocate_entity(id, before.position);
        auto& body = *ctx_.entity(id);
        const auto at = body.position;
        body = before;
        body.position = at;
    });
    each([&](EntityId id, const Entity& before) {
        for (const auto rider : detail::travel::riders(before)) {
            if (ctx_.peek_entity(rider) && !ctx_.vehicle_of(rider).value) ctx_.bind_vehicle(rider, id);
            else detail::travel::forget_rider(*ctx_.entity(id), rider);
        }
    });
    for (const auto& [key, before] : touched_.players_) {
        const auto* now = ctx_.peek_player(key);
        if (!before || !now || now->avatar.has_value() != before->avatar.has_value()) continue;
        if (now->avatar && now->avatar->dimension != before->avatar->dimension) continue;
        if (now->avatar && now->avatar->position != before->avatar->position) {
            const CommandActorLevel scope(ctx_, before->avatar->dimension);
            ctx_.relocate_player(key, before->avatar->position);
        }
        ctx_.player(key) = *before;
    }
}

bool StateWard::settle() {
    if (!open_) return true;
    const auto why = fault();
    if (!why) return true;
    undo();
    ctx_.state_refused(*why);
    return false;
}
} // namespace circuit::gameplay
