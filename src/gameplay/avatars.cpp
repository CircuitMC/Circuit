// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/avatars.hpp>
#include <circuit/contracts/game_mode.hpp>
#include "player_spawn.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/player.hpp>
#include "plate_internal.hpp"
#include <algorithm>
#include <utility>

namespace circuit::gameplay {
namespace {
using namespace contracts;

bool enabled(const RuleContext& ctx) { return has_player_rules(ctx.bundle().rules->id); }

Result<PlayerPresence> join(RuleContext& ctx, PlayerPresence p) {
    if (p.held > 8) return std::unexpected(ErrorCode::invalid_argument);
    if (!enabled(ctx)) return p;
    if (p.player == PlayerKey{}) return std::unexpected(ErrorCode::invalid_argument);
    const auto* inv = ctx.peek_player(p.player);
    if (!p.present) {
        if (inv && inv->avatar && inv->avatar->sleeping_at) {
            if (inv->avatar->dimension != ctx.dimension()) return std::unexpected(ErrorCode::not_usable);
            detail::leave_bed(ctx, p.player, ctx.player(p.player).avatar.value(), detail::WakeReason::interrupted);
        }
        return p;
    }
    PlayerAvatar a;
    if (inv && inv->avatar) {
        a = *inv->avatar;
        if (a.living.dead || a.awaiting_credits) return std::unexpected(ErrorCode::not_usable);
    }
    const bool leaving = a.sleeping_at && (a.position != p.position || p.spectator || a.dimension != ctx.dimension());
    if (leaving) {
        if (a.dimension != ctx.dimension()) return std::unexpected(ErrorCode::not_usable);
        a.sleeping_at.reset();
        a.sleep_timer = 0;
    }
    if (a.dimension != ctx.dimension() || a.position != p.position || !ctx.presence_of(p.player)) {
        a.on_ground = a.sprinting = false;
        a.fall_distance = 0;
    }
    if (a.dimension != ctx.dimension()) {
        const auto cooldown = a.portal.cooldown;
        a.portal = {};
        a.portal.cooldown = cooldown;
    }
    a.position = p.position;
    a.dimension = ctx.dimension();
    a.held = p.held;
    if (p.spectator) a.game_mode = 3;
    else if (a.game_mode == 3) a.game_mode = 1;
    if (!living::valid(a)) return std::unexpected(ErrorCode::out_of_bounds);
    if (leaving) detail::leave_bed(ctx, p.player, ctx.player(p.player).avatar.value(), detail::WakeReason::interrupted);
    ctx.player(p.player).avatar = std::move(a);
    return p;
}

Result<void> update(RuleContext& ctx, PlayerInventory& inv, PlayerAvatar& a, const CommandBody& body, player::Pose pose) {
    if (auto* m = std::get_if<PlayerMove>(&body); m && a.sleeping_at && m->position != a.position)
        return std::unexpected(ErrorCode::not_usable);
    if (auto* m = std::get_if<PlayerMove>(&body))
        return player::move(ctx, inv, a, m->position, m->yaw, m->pitch, m->on_ground, m->sprinting, pose);
    if (auto* m = std::get_if<PlayerMode>(&body)) {
        if (!valid_player_mode(m->mode, (m->adventure || m->forced) && ctx.bundle().rules->id == portal_rules) ||
            (m->adventure && m->mode != 2)) return std::unexpected(ErrorCode::invalid_argument);
        if (a.sleeping_at && m->mode == 3)
            detail::leave_bed(ctx, m->player, a, detail::WakeReason::interrupted);
        if (a.game_mode != m->mode) {
            a.game_mode = m->mode;
            a.fall_distance = 0;
            a.sprinting = false;
        }
        return {};
    }
    if (auto* h = std::get_if<PlayerHurt>(&body))
        return player::hurt(ctx, inv, a, static_cast<Harm>(h->kind), h->amount);
    const auto& e = std::get<PlayerEffect>(body);
    return player::effect(ctx, inv, a, e.id, e.amplifier, e.duration, e.hidden, e.ambient);
}
} // namespace

bool PlayerPortalState::valid(contracts::DimensionId dim) const noexcept {
    if (!contracts::valid_dimension(static_cast<std::uint8_t>(dim)) || charge < 0 || cooldown > cooldown_ticks)
        return false;
    if (cooldown) return !charge && !nether_entry && !end_entry;
    if (end_entry) return !charge && !nether_entry && dim != contracts::DimensionId::the_nether;
    if (dim == contracts::DimensionId::the_end) return !nether_entry && !charge;
    if (!nether_entry) return true;
    if (!contracts::within_border(*nether_entry)) return false;
    return dim == contracts::DimensionId::overworld ? nether_entry->y >= -64 && nether_entry->y < 320
                                                    : nether_entry->y >= 0 && nether_entry->y < 256;
}

bool valid_avatars(const WorldDump& state, bool players, bool travel, bool adventure) {
    std::map<PlayerKey, const PlayerAvatar*> by_key;
    for (const auto& inv : state.players) {
        if (!inv.avatar) continue;
        if (!travel && inv.avatar->has_travel_data()) return false;
        if (!players || inv.player == PlayerKey{} || !valid_player_mode(inv.avatar->game_mode, adventure) ||
            !living::valid(*inv.avatar) ||
            !by_key.emplace(inv.player, &*inv.avatar).second) return false;
    }
    if (!players) return true;
    for (const auto& level : state.levels) {
        for (const auto& p : level.presences) {
            auto it = by_key.find(p.player);
            if (it == by_key.end()) return false;
            const auto& a = *it->second;
            if (a.living.dead || a.awaiting_credits || a.position != p.position || a.dimension != level.dimension ||
                (a.game_mode == 3) != p.spectator || a.held != p.held) return false;
            by_key.erase(it);
        }
    }
    return true;
}

bool avatar_input(const CommandBody& b) {
    return std::holds_alternative<PlayerPresence>(b) || std::holds_alternative<PlayerMove>(b) ||
           std::holds_alternative<PlayerMode>(b) || std::holds_alternative<PlayerHurt>(b) ||
           std::holds_alternative<PlayerEffect>(b) || std::holds_alternative<PlayerResume>(b) ||
           std::holds_alternative<PlayerRespawn>(b) || std::holds_alternative<PlayerSneak>(b) ||
           std::holds_alternative<PlayerWake>(b) || std::holds_alternative<PlayerShield>(b);
}

void AvatarPoses::sample(RuleContext& ctx, PlayerKey key, Vec3 feet, bool spectator) {
    const auto pose = spectator ? 0 : player::forced_pose(feet, [&](BlockPos cell) -> std::span<const registry::Box> {
        if (!within_border(cell) || !ctx.world().contains_y(cell.y)) return {};
        return physics::collision_boxes(ctx.block(cell), ctx.bundle().schema.content_release);
    });
    const auto* inv = ctx.peek_player(key);
    const bool shell = inv && player::wears_turtle_shell(*inv);
    if (pose || shell) poses_[key] = {{pose}, shell};
    else forget(key);
}

void AvatarPoses::reset_pose(PlayerKey key) {
    if (const auto it = poses_.find(key); it != poses_.end()) {
        it->second.pose = {};
        it->second.movement.reset();
    }
}

void AvatarPoses::moved(PlayerKey key, player::TickState::Movement move) {
    auto& path = poses_[key].movement;
    if (path && path->level == move.level && path->to == move.from) path->to = move.to;
    else path = move;
}

player::TickState AvatarPoses::get(PlayerKey key) const {
    const auto it = poses_.find(key);
    return it == poses_.end() ? player::TickState{} : it->second;
}

Result<PlayerPresence> apply_avatar(RuleContext& ctx, const CommandBody& body, AvatarPoses& poses, AttackHands& hands) {
    if (const auto* p = std::get_if<PlayerPresence>(&body)) {
        const auto result = join(ctx, *p);
        if (result && enabled(ctx)) {
            const auto prior = ctx.presence_of(p->player);
            if (!p->present || !prior || p->spectator) hands.erase(p->player);
            if (!p->present || !prior) poses.forget(p->player);
            else if (prior->position != p->position || p->spectator) poses.reset_pose(p->player);
        }
        return result;
    }
    if (!enabled(ctx)) return std::unexpected(ErrorCode::unknown_command);
    if (const auto* p = std::get_if<PlayerShield>(&body)) {
        if (ctx.bundle().rules->id != portal_rules) return std::unexpected(ErrorCode::unknown_command);
        const auto prior = ctx.presence_of(p->player);
        const auto* inv = ctx.peek_player(p->player);
        if (!prior || prior->spectator || !inv || !inv->avatar) return std::unexpected(ErrorCode::not_usable);
        const auto& a = *inv->avatar;
        if (a.living.dead || a.sleeping_at || a.awaiting_credits || a.dimension != ctx.dimension() ||
            a.position != prior->position || a.held != prior->held || a.held > 8 ||
            (p->slot != offhand_slot && p->slot != hotbar_first + a.held) ||
            inv->slots[p->slot].empty() || inv->slots[p->slot].item != items::shield)
            return std::unexpected(ErrorCode::not_usable);
        poses.guard(p->player, p->slot);
        return PlayerPresence{p->player, prior->position, false, true, prior->held};
    }
    if (const auto* p = std::get_if<PlayerWake>(&body)) {
        const auto prior = ctx.presence_of(p->player);
        if (!prior || prior->spectator) return std::unexpected(ErrorCode::not_usable);
        auto& a = ctx.player(p->player).avatar.value();
        if (!a.sleeping_at) return std::unexpected(ErrorCode::not_usable);
        detail::leave_bed(ctx, p->player, a, detail::WakeReason::manual);
        poses.reset_pose(p->player);
        return PlayerPresence{p->player, a.position, false, true, prior->held};
    }
    if (const auto* p = std::get_if<PlayerSneak>(&body)) {
        const auto prior = ctx.presence_of(p->player);
        if (!prior || prior->spectator) return std::unexpected(ErrorCode::not_usable);
        poses.sneak(p->player, p->held);
        return PlayerPresence{p->player, prior->position, false, true, prior->held};
    }
    if (const auto* p = std::get_if<PlayerRespawn>(&body)) {
        const auto* inv = ctx.peek_player(p->player);
        if (!inv || !inv->avatar || (!inv->avatar->living.dead && !inv->avatar->awaiting_credits))
            return std::unexpected(ErrorCode::not_usable);
        const auto& prior = *inv->avatar;
        const auto level = prior.respawn ? prior.respawn->dimension : DimensionId::overworld;
        if (ctx.dimension() != level) return std::unexpected(ErrorCode::not_usable);
        const auto landing = detail::personal_spawn(ctx, prior);
        if (!landing) return std::unexpected(landing.error());
        PlayerAvatar fresh;
        if (prior.awaiting_credits) {
            fresh = prior;
            fresh.dimension = DimensionId::overworld;
            fresh.awaiting_credits = false;
            fresh.on_ground = false;
            fresh.fall_distance = 0;
            fresh.yaw = fresh.pitch = 0;
        }
        fresh.last_death = prior.last_death;
        fresh.seen_credits = prior.seen_credits || prior.awaiting_credits;
        fresh.position = p->position;
        if (*landing) {
            fresh.dimension = level;
            fresh.position = (*landing)->position;
            fresh.yaw = (*landing)->yaw;
            fresh.respawn = prior.respawn;
        } else {
            fresh.respawn.reset();
        }
        fresh.game_mode = inv->avatar->game_mode;
        fresh.held = inv->avatar->held;
        if (!living::valid(fresh)) return std::unexpected(ErrorCode::out_of_bounds);
        ctx.player(p->player).avatar = fresh;
        hands.erase(p->player);
        poses.forget(p->player);
        return PlayerPresence{p->player, fresh.position, fresh.game_mode == 3, true, fresh.held};
    }
    if (const auto* p = std::get_if<PlayerResume>(&body)) {
        if (p->held > 8) return std::unexpected(ErrorCode::invalid_argument);
        const auto* inv = ctx.peek_player(p->player);
        if (!inv || !inv->avatar || inv->avatar->living.dead || inv->avatar->awaiting_credits ||
            inv->avatar->dimension != ctx.dimension())
            return std::unexpected(ErrorCode::not_usable);
        auto& inventory = ctx.player(p->player);
        auto& a = inventory.avatar.value();
        // The same command selects a hotbar slot during play. A slot
        // change must not move the tick's collision snapshot forward.
        if (!ctx.presence_of(p->player)) {
            hands.erase(p->player);
            poses.sample(ctx, p->player, a.position, a.game_mode == 3);
        } else if (a.game_mode != 3 && a.held != p->held) {
            hands.try_emplace(p->player, inventory.slots[hotbar_first + a.held]);
        }
        a.held = p->held;
        return PlayerPresence{p->player, a.position, a.game_mode == 3, true, p->held};
    }
    PlayerKey key;
    if (const auto* m = std::get_if<PlayerMove>(&body)) key = m->player;
    else if (const auto* mode = std::get_if<PlayerMode>(&body)) key = mode->player;
    else if (const auto* h = std::get_if<PlayerHurt>(&body)) key = h->player;
    else if (const auto* e = std::get_if<PlayerEffect>(&body)) key = e->player;
    else return std::unexpected(ErrorCode::unknown_command);
    if (!ctx.presence_of(key)) {
        const auto* mode = std::get_if<PlayerMode>(&body);
        const auto* known = ctx.peek_player(key);
        if (!mode || !mode->forced || !known || !known->avatar || known->avatar->dimension != ctx.dimension() ||
            (!known->avatar->living.dead && !known->avatar->awaiting_credits))
            return std::unexpected(ErrorCode::not_usable);
        // A forced change does not run the death transition twice and
        // cannot put a player back into the world before respawn.
        auto& absent = *ctx.player(key).avatar;
        absent.game_mode = mode->mode;
        return PlayerPresence{key, absent.position, mode->mode == 3, false, absent.held};
    }
    auto& inv = ctx.player(key);
    auto& a = inv.avatar.value();
    const auto from = a.position;
    if (auto r = update(ctx, inv, a, body, poses.get(key).pose); !r) return std::unexpected(r.error());
    if (from != a.position && std::holds_alternative<PlayerMove>(body) && a.game_mode != 3 &&
        ctx.bundle().protocol == 772 && ctx.bundle().rules->id == portal_rules)
        poses.moved(key, {ctx.dimension(), from, a.position});
    if (a.living.dead || a.game_mode == 3) hands.erase(key);
    if (a.living.dead) {
        poses.forget(key);
        player_death(ctx, key, a);
    } else if (a.game_mode == 3) poses.reset_pose(key);
    return PlayerPresence{key, a.position, a.game_mode == 3, !a.living.dead, a.held};
}

bool tick_avatars(RuleContext& ctx, std::map<PlayerKey, Presence>& players, const AvatarPoses& poses,
                  bool raining, bool skipped) {
    bool changed = false;
    for (auto it = players.begin(); it != players.end();) {
        const auto key = it->first;
        auto& inv = ctx.player(key);
        auto& a = inv.avatar.value();
        if (a.has_sleep_data()) {
            detail::tick_sleep(ctx, key, a, skipped);
            if (a.position != it->second.position) {
                it->second.position = a.position;
                changed = true;
            }
        }
        player::tick(ctx, inv, a, poses.get(key), raining);
        if (a.living.dead) {
            player_death(ctx, key, a);
            it = players.erase(it);
            changed = true;
        } else ++it;
    }
    if (ctx.bundle().rules->id == contracts::portal_rules)
        for (const auto& entry : players) detail::check_player_plates(ctx, entry.second);
    return changed;
}
} // namespace circuit::gameplay
