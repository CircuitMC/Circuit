// SPDX-License-Identifier: AGPL-3.0-only
#include "mount.hpp"
#include "boat.hpp"
#include "internal.hpp"
#include "player_section.hpp"
#include <circuit/gameplay/shifted_shapes.hpp>
#include <set>
#include <circuit/gameplay/avatars.hpp>
#include <circuit/contracts/game_mode.hpp>
#include "player_spawn.hpp"
#include "trident_use.hpp"
#include "glide.hpp"
#include "tread.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/player.hpp>
#include "plate_internal.hpp"
#include <algorithm>
#include <utility>

namespace circuit::gameplay {
namespace {
using namespace contracts;

bool enabled(const RuleContext& ctx) { return has_player_rules(ctx.bundle().rules->id); }

// FallFlying and its inertial motion survive the player leaving play.
// Movement packet history and the Riptide strike belong to the old turn.
void clear_step(PlayerAvatar& a) {
    const auto flight = a.glide;
    a.clear_motion();
    a.glide = flight;
    if (flight) a.vertical_motion = std::clamp(flight->motion.y, -4., 0.);
}

Result<PlayerPresence> join(RuleContext& ctx, PlayerPresence p) {
    if (p.held > 8) return std::unexpected(ErrorCode::invalid_argument);
    if (!enabled(ctx)) return p;
    if (p.player == PlayerKey{}) return std::unexpected(ErrorCode::invalid_argument);
    const auto* inv = ctx.peek_player(p.player);
    if (!p.present) {
        if (inv && inv->merchant.read().open()) detail::check_merchant(ctx, *inv, true);
        if (inv && inv->avatar && inv->avatar->vehicle.value) {
            if (inv->avatar->dimension != ctx.dimension()) return std::unexpected(ErrorCode::not_usable);
            detail::boats::detach(ctx, p.player);
        }
        if (inv && inv->avatar && inv->avatar->sleeping_at) {
            if (inv->avatar->dimension != ctx.dimension()) return std::unexpected(ErrorCode::not_usable);
            detail::leave_bed(ctx, p.player, ctx.player(p.player).avatar.value(), detail::WakeReason::interrupted);
        }
        if (inv && inv->avatar && inv->avatar->dimension == ctx.dimension() && inv->avatar->has_motion_data())
            clear_step(*ctx.player(p.player).avatar);
        if (inv && inv->avatar && inv->avatar->loading) ctx.player(p.player).avatar->loading = 0;
        return p;
    }
    PlayerAvatar a;
    if (inv && inv->avatar) {
        a = *inv->avatar;
        if (a.living.dead || a.awaiting_credits) return std::unexpected(ErrorCode::not_usable);
        if (!ctx.presence_of(p.player)) a.loading = 0; // of a session that is gone
    }
    const bool leaving = a.sleeping_at && (a.position != p.position || p.spectator || a.dimension != ctx.dimension());
    if (leaving) {
        if (a.dimension != ctx.dimension()) return std::unexpected(ErrorCode::not_usable);
        a.sleeping_at.reset();
        a.sleep_timer = 0;
    }
    if (a.dimension != ctx.dimension() || a.position != p.position || !ctx.presence_of(p.player)) {
        clear_step(a);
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
    if (p.spectator) { a.clear_motion(); a.game_mode = 3; }
    else if (a.game_mode == 3) a.game_mode = 1;
    if (!living::valid(a)) return std::unexpected(ErrorCode::out_of_bounds);
    if (a.vehicle.value && (!inv || !inv->avatar || inv->avatar->dimension != ctx.dimension() ||
                            inv->avatar->position != p.position || p.spectator || !ctx.presence_of(p.player))) {
        if (!inv || !inv->avatar || inv->avatar->dimension != ctx.dimension())
            return std::unexpected(ErrorCode::not_usable);
        detail::boats::detach(ctx, p.player);
        a.vehicle = {};
    }
    if (leaving) detail::leave_bed(ctx, p.player, ctx.player(p.player).avatar.value(), detail::WakeReason::interrupted);
    auto& joined = ctx.player(p.player);
    if (ctx.bundle().rules->id == portal_rules) {
        auto& profile = joined.profile;
        profile.enter();
        if (joined.avatar) {
            const auto& old = *joined.avatar;
            if (old.dimension != a.dimension && a.dimension == DimensionId::the_nether)
                profile.entered_nether = old.position;
            if (old.game_mode != a.game_mode) profile.flying = old.game_mode == 3 && a.game_mode == 1;
        }
        if (a.dimension != DimensionId::the_nether) profile.entered_nether.reset();
    }
    joined.avatar = std::move(a);
    if (joined.merchant.read().open()) detail::check_merchant(ctx, joined);
    return p;
}

Result<void> update(RuleContext& ctx, PlayerInventory& inv, PlayerAvatar& a, const CommandBody& body, player::Pose pose) {
    if (const auto* m = contracts::get_if<PlayerMove>(&body); m && a.vehicle.value) {
        if (!contracts::finite(m->position) || !std::isfinite(m->yaw) || !std::isfinite(m->pitch))
            return std::unexpected(ErrorCode::invalid_argument);
        const auto* hull = ctx.peek_entity(a.vehicle);
        if (!hull || (!hull->is_vehicle() && !detail::mounts::rideable(hull->kind))) return std::unexpected(ErrorCode::not_usable);
        a.yaw = m->yaw;
        a.pitch = std::clamp(m->pitch, -90.f, 90.f);
        if (hull->kind == EntityKind::boat) detail::boats::constrain(a, hull->boat().yaw);
        return {};
    }
    if (auto* m = contracts::get_if<PlayerMove>(&body); m && a.sleeping_at && m->position != a.position)
        return std::unexpected(ErrorCode::not_usable);
    if (auto* m = contracts::get_if<PlayerMove>(&body))
        return player::move(ctx, inv, a, m->position, m->yaw, m->pitch, m->on_ground, m->sprinting, pose);
    if (auto* m = contracts::get_if<PlayerMode>(&body)) {
        if (!valid_player_mode(m->mode, (m->adventure || m->forced) && ctx.bundle().rules->id == portal_rules) ||
            (m->adventure && m->mode != 2)) return std::unexpected(ErrorCode::invalid_argument);
        if (a.vehicle.value && m->mode == 3) detail::boats::detach(ctx, m->player, true);
        if (a.sleeping_at && m->mode == 3)
            detail::leave_bed(ctx, m->player, a, detail::WakeReason::interrupted);
        if (a.game_mode != m->mode) {
            if (m->mode == 3) a.clear_motion();
            if (ctx.bundle().rules->id == portal_rules)
                inv.profile.flying = a.game_mode == 3 && m->mode == 1;
            a.game_mode = m->mode;
            a.fall_distance = 0;
            a.sprinting = false;
        }
        return {};
    }
    if (auto* h = contracts::get_if<PlayerHurt>(&body))
        return player::hurt(ctx, inv, a, static_cast<Harm>(h->kind), h->amount);
    const auto& e = contracts::get<PlayerEffect>(body);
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

bool valid_avatars(const WorldDump& state, bool players, bool travel, bool adventure, bool locator) {
    std::map<PlayerKey, const PlayerAvatar*> by_key;
    for (const auto& inv : state.players) {
        if (!inv.avatar) continue;
        if (!inv.avatar->footsteps.valid()) return false;
        if (!inv.avatar->locator.read().valid(true) || (!locator && inv.avatar->locator.read().active())) return false;
        if (!travel && (inv.avatar->has_travel_data() || inv.avatar->has_motion_data())) return false;
        if (!players || inv.player == PlayerKey{} || !valid_player_mode(inv.avatar->game_mode, adventure) ||
            !living::valid(*inv.avatar) ||
            !by_key.emplace(inv.player, &*inv.avatar).second) return false;
    }
    if (!players) return true;
    for (const auto& level : state.levels) {
        std::set<std::pair<decltype(detail::player_section({})), std::uint64_t>> ranks;
        for (const auto& p : level.presences) {
            if (!contracts::finite(p.position) ||
                (p.arrival && !ranks.emplace(detail::player_section(p.position), p.arrival).second)) return false;
            auto it = by_key.find(p.player);
            if (it == by_key.end()) return false;
            const auto& a = *it->second;
            if (a.living.dead || a.awaiting_credits || a.position != p.position || a.dimension != level.dimension ||
                (a.game_mode == 3) != p.spectator || a.held != p.held) return false;
            by_key.erase(it);
        }
        for (const auto& e : level.entities) {
            if (!e.undead_family()) continue;
            if (!e.matches_kind()) return false;
            const auto& body = e.undead();
            if (body.arrival() && (!body.can_pick_up_loot || !contracts::finite(e.position) ||
                !ranks.emplace(detail::player_section(e.position), body.arrival()).second)) return false;
        }
    }
    return true;
}

std::optional<DimensionId> departure(RuleContext& ctx, const CommandBody& body) {
    const auto* p = contracts::get_if<PlayerPresence>(&body);
    if (!p || !p->present || p->held > 8 || ctx.bundle().rules->id != portal_rules) return {};
    const auto* inv = ctx.peek_player(p->player);
    if (!inv || !inv->avatar) return {};
    auto next = *inv->avatar;
    const auto from = next.dimension;
    if (from == ctx.dimension() || (!next.vehicle.value && !next.sleeping_at) || next.living.dead || next.awaiting_credits)
        return {};
    next.vehicle = {};
    next.sleeping_at.reset();
    next.sleep_timer = 0;
    next.position = p->position;
    if (!living::valid(next)) return {}; // the presence will be refused
    return from;
}

void depart(RuleContext& ctx, PlayerKey key) {
    detail::boats::detach(ctx, key);
    if (auto& a = ctx.player(key).avatar.value(); a.sleeping_at) detail::leave_bed(ctx, key, a, detail::WakeReason::interrupted);
}

bool apply_transport(RuleContext& ctx, const PlayerTransport& move, DimensionId destination,
                     AvatarPoses& poses, AttackHands& hands) {
    using Mode = PlayerTransport::Mode;
    if (ctx.bundle().rules->id != portal_rules || !move.valid() ||
        !valid_dimension(static_cast<std::uint8_t>(destination))) return false;
    const auto prior = ctx.presence_of(move.player);
    const auto* inv = ctx.peek_player(move.player);
    if (!prior || !inv || !inv->avatar) return false;
    auto next = *inv->avatar;
    if (next.dimension != ctx.dimension() || next.living.dead || next.awaiting_credits ||
        prior->position != next.position) return false;
    if (move.mode != Mode::teleport && ctx.dimension() != destination) return false;
    // A raw rotation changes the client first. Its next movement packet
    // establishes the simulation angles. A facing change acts immediately.
    if (move.mode == Mode::rotate) return true;
    next.yaw = std::fmod(move.yaw + ((move.relative & 8) ? next.yaw : 0.f), 360.f);
    next.pitch = std::clamp(move.pitch + ((move.relative & 16) ? next.pitch : 0.f), -90.f, 90.f);
    if (move.mode == Mode::teleport) {
        if (ctx.dimension() != destination && (inv->viewing || inv->drag_stage)) return false;
        if (next.sleeping_at) {
            next.sleeping_at.reset();
            next.sleep_timer = 0;
        }
        next.position = move.position;
        next.dimension = destination;
        next.on_ground = next.sprinting = false;
        next.fall_distance = 0;
        clear_step(next);
        if (destination != ctx.dimension()) {
            const auto cooldown = next.portal.cooldown;
            next.portal = {};
            next.portal.cooldown = cooldown;
        }
    }
    if (!living::valid(next)) return false;
    auto& player = ctx.player(move.player);
    if (move.mode == Mode::teleport) {
        if (next.vehicle.value) {
            detail::boats::detach(ctx, move.player);
            next.vehicle = {};
        }
        if (player.avatar->sleeping_at)
            detail::leave_bed(ctx, move.player, *player.avatar, detail::WakeReason::interrupted);
        if (destination != ctx.dimension()) {
            if (destination == DimensionId::the_nether) player.profile.entered_nether = prior->position;
            else player.profile.entered_nether.reset();
            poses.forget(move.player);
            hands.erase(move.player);
        } else poses.reset_pose(move.player);
        poses.relocated(move.player);
    }
    player.avatar = std::move(next);
    return true;
}

bool avatar_input(const CommandBody& b) {
    return contracts::holds_alternative<PlayerPresence>(b) || contracts::holds_alternative<PlayerMove>(b) ||
           contracts::holds_alternative<PlayerMode>(b) || contracts::holds_alternative<PlayerHurt>(b) ||
           contracts::holds_alternative<PlayerEffect>(b) || contracts::holds_alternative<PlayerResume>(b) ||
           contracts::holds_alternative<PlayerRespawn>(b) || contracts::holds_alternative<PlayerSneak>(b) ||
           contracts::holds_alternative<PlayerWake>(b) || contracts::holds_alternative<PlayerShield>(b) ||
           contracts::holds_alternative<PlayerFrozenTick>(b) || contracts::holds_alternative<PlayerGlide>(b);
}

void AvatarPoses::sample(RuleContext& ctx, PlayerKey key, Vec3 feet, bool spectator) {
    const auto* inv = ctx.peek_player(key);
    const auto scale = inv && inv->avatar ? player::scale(inv->avatar->living) : 1.f;
    const auto pose = spectator ? 0 : player::forced_pose(feet, [&](BlockPos cell) -> std::span<const registry::Box> {
        if (!within_border(cell) || !ctx.world().contains_y(cell.y)) return {};
        return physics::collision_boxes(ctx.block(cell), cell, ctx.bundle());
    }, scale);
    const bool shell = inv && player::wears_turtle_shell(*inv);
    const bool spinning = inv && inv->avatar && inv->avatar->spin_ticks && !spectator;
    const bool gliding = inv && inv->avatar && inv->avatar->glide && !spectator;
    if (pose || shell || spinning || gliding || scale != 1.f) poses_[key] = {{spinning ? 4 : gliding ? 1 : pose, false, scale}, shell};
    else forget(key);
}

void AvatarPoses::reset_pose(PlayerKey key) {
    if (const auto it = poses_.find(key); it != poses_.end()) {
        it->second.pose = {0, false, it->second.pose.scale};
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
    if (const auto* p = contracts::get_if<PlayerPresence>(&body)) {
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
    if (const auto* p = contracts::get_if<PlayerShield>(&body)) {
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
    if (const auto* p = contracts::get_if<PlayerWake>(&body)) {
        const auto prior = ctx.presence_of(p->player);
        if (!prior || prior->spectator) return std::unexpected(ErrorCode::not_usable);
        auto& a = ctx.player(p->player).avatar.value();
        if (!a.sleeping_at) return std::unexpected(ErrorCode::not_usable);
        detail::leave_bed(ctx, p->player, a, detail::WakeReason::manual);
        poses.reset_pose(p->player);
        return PlayerPresence{p->player, a.position, false, true, prior->held};
    }
    if (const auto* p = contracts::get_if<PlayerSneak>(&body)) {
        const auto prior = ctx.presence_of(p->player);
        if (!prior || prior->spectator) return std::unexpected(ErrorCode::not_usable);
        poses.sneak(p->player, p->held);
        return PlayerPresence{p->player, prior->position, false, true, prior->held};
    }
    if (const auto* p = contracts::get_if<PlayerRespawn>(&body)) {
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
            fresh.clear_motion();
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
        fresh.game_mode = prior.living.dead && ctx.host_rules().hardcore ? 3 : inv->avatar->game_mode;
        fresh.held = inv->avatar->held;
        fresh.labels = inv->avatar->labels;
        // Death ends the modifiers and leaves the bases. The way home from the
        // End keeps both (survival/attributes_kept).
        fresh.living.attributes = prior.living.dead ? living::bases_only(prior.living.attributes) : prior.living.attributes;
        fresh.living.health = static_cast<float>(living::attribute(fresh.living, attributes::Attribute::max_health));
        if (!living::valid(fresh)) return std::unexpected(ErrorCode::out_of_bounds);
        auto& resumed = ctx.player(p->player);
        if (ctx.bundle().rules->id == portal_rules) {
            auto& profile = resumed.profile;
            profile.enter();
            profile.entered_nether.reset();
            // Hardcore can change the mode without a PlayerMode command.
            if (fresh.game_mode != 1) profile.flying = false;
            if (prior.living.dead) profile.contact = {};
            if (prior.living.dead && !ctx.game_rule("keepInventory") && prior.game_mode != 3) {
                profile.score = 0;
                // A dead player imported before respawn can still carry the
                // original experience counters, even after the orbs dropped.
                resumed.xp_level = resumed.xp_total = 0;
                resumed.xp_progress = 0;
            }
        }
        resumed.avatar = fresh;
        hands.erase(p->player);
        poses.forget(p->player);
        return PlayerPresence{p->player, fresh.position, fresh.game_mode == 3, true, fresh.held};
    }
    if (const auto* p = contracts::get_if<PlayerResume>(&body)) {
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
            inventory.profile.enter();
            a.loading = 0;
            hands.erase(p->player);
            poses.sample(ctx, p->player, a.position, a.game_mode == 3);
        } else if (a.game_mode != 3 && a.held != p->held) {
            hands.try_emplace(p->player, inventory.slots[hotbar_first + a.held]);
        }
        a.held = p->held;
        return PlayerPresence{p->player, a.position, a.game_mode == 3, true, p->held};
    }
    PlayerKey key;
    if (const auto* m = contracts::get_if<PlayerMove>(&body)) key = m->player;
    else if (const auto* mode = contracts::get_if<PlayerMode>(&body)) key = mode->player;
    else if (const auto* h = contracts::get_if<PlayerHurt>(&body)) key = h->player;
    else if (const auto* e = contracts::get_if<PlayerEffect>(&body)) key = e->player;
    else if (const auto* glide = contracts::get_if<PlayerGlide>(&body)) {
        if (ctx.bundle().rules->id != portal_rules) return std::unexpected(ErrorCode::unknown_command);
        key = glide->player;
    } else if (const auto* turn = contracts::get_if<PlayerFrozenTick>(&body)) {
        if (ctx.bundle().rules->id != portal_rules) return std::unexpected(ErrorCode::unknown_command);
        key = turn->player;
    }
    else return std::unexpected(ErrorCode::unknown_command);
    if (!ctx.presence_of(key)) {
        const auto* mode = contracts::get_if<PlayerMode>(&body);
        const auto* known = ctx.peek_player(key);
        if (!mode || !mode->forced || !known || !known->avatar || known->avatar->dimension != ctx.dimension() ||
            (!known->avatar->living.dead && !known->avatar->awaiting_credits))
            return std::unexpected(ErrorCode::not_usable);
        // A forced change does not run the death transition twice and
        // cannot put a player back into the world before respawn.
        auto& inventory = ctx.player(key);
        auto& absent = *inventory.avatar;
        if (ctx.bundle().rules->id == portal_rules && absent.game_mode != mode->mode)
            inventory.profile.flying = absent.game_mode == 3 && mode->mode == 1;
        absent.game_mode = mode->mode;
        return PlayerPresence{key, absent.position, mode->mode == 3, false, absent.held};
    }
    // Both official servers skip the positions a client sent before it heard
    // of a teleport (creatures/teleport_gliding).
    if (contracts::holds_alternative<PlayerMove>(body) && poses.stale(key)) return std::unexpected(ErrorCode::stale_view);
    auto& inv = ctx.player(key);
    auto& a = inv.avatar.value();
    const auto from = a.position;
    const auto* walk = contracts::get_if<PlayerMove>(&body);
    const auto field = walk ? detail::tread::field(ctx, walk->position) : std::nullopt;
    if (contracts::holds_alternative<PlayerGlide>(body)) {
        if (a.dimension != ctx.dimension() || a.living.dead || a.awaiting_credits || a.sleeping_at)
            return std::unexpected(ErrorCode::not_usable);
        if (a.vehicle.value) return std::unexpected(ErrorCode::not_usable);
        detail::request_glide(ctx, inv, a, poses.get(key).pose);
    } else if (contracts::holds_alternative<PlayerFrozenTick>(body)) {
        // Level time, sleepers, portal travel, and the independently driven
        // Riptide clock must not advance with this player's living state.
        const auto state = poses.get(key);
        player::tick(ctx, inv, a, state, ctx.sky().raining);
        // The path and guard were consumed on this turn. Retain the held
        // sneak button and take the next collision and equipment snapshot.
        hands.erase(key);
        if (!a.living.dead) {
            poses.forget(key);
            poses.sample(ctx, key, a.position, a.game_mode == 3);
            poses.sneak(key, state.pose.sneaking);
        }
    } else if (auto r = update(ctx, inv, a, body, poses.get(key).pose); !r) {
        return std::unexpected(r.error());
    }
    inv.profile.enter();
    if (contracts::holds_alternative<PlayerMove>(body) && a.game_mode != 3 && ctx.bundle().rules->id == portal_rules) {
        a.recent_motion = {a.position.x - from.x, a.position.y - from.y, a.position.z - from.z};
        if (from != a.position && (ctx.bundle().protocol == 772 || a.spin_ticks))
            poses.moved(key, {ctx.dimension(), from, a.position});
        // The fall turned the field into dirt, which now fills their feet.
        if (field && !detail::tread::field(ctx, a.position)) {
            ctx.relocate_player(key, a.position);
            detail::tread::lift(ctx, *field, key, a.position);
        }
    }
    if (inv.merchant.read().open()) detail::check_merchant(ctx, inv);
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
        ctx.player_turn(key);
        auto& inv = ctx.player(key);
        auto& a = inv.avatar.value();
        if (a.has_sleep_data()) {
            detail::tick_sleep(ctx, key, a, skipped);
            if (a.position != it->second.position) {
                ctx.relocate_player(key, a.position);
                changed = true;
            }
        }
        const auto state = poses.get(key);
        player::tick(ctx, inv, a, state, raining);
        if (inv.merchant.read().open()) detail::check_merchant(ctx, inv);
        // The melee path reports a reflected lethal hit itself.
        if (a.living.dead) player_death(ctx, key, a);
        else if (a.spin_ticks) detail::spin_step(ctx, inv, state, 0);
        if (a.living.dead) {
            it = players.erase(it);
            changed = true;
        } else ++it;
    }
    if (ctx.bundle().rules->id == contracts::portal_rules)
        for (const auto& entry : players) {
            ctx.player_turn(entry.first);
            detail::check_player_plates(ctx, entry.second);
        }
    return changed;
}
} // namespace circuit::gameplay
