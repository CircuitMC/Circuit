// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/player.hpp>
#include <algorithm>
#include <utility>

namespace circuit::gameplay {
namespace {
using namespace contracts;

bool enabled(const RuleContext& ctx) { return ctx.bundle().rules->id == player_rules; }

Result<PlayerPresence> join(RuleContext& ctx, PlayerPresence p) {
    if (p.held > 8) return std::unexpected(ErrorCode::invalid_argument);
    if (!enabled(ctx)) return p;
    if (p.player == PlayerKey{}) return std::unexpected(ErrorCode::invalid_argument);
    if (!p.present) return p;
    const auto* inv = ctx.peek_player(p.player);
    PlayerAvatar a;
    if (inv && inv->avatar) {
        a = *inv->avatar;
        if (a.living.dead) return std::unexpected(ErrorCode::not_usable);
    }
    if (a.dimension != ctx.dimension() || a.position != p.position || !ctx.presence_of(p.player)) {
        a.on_ground = a.sprinting = false;
        a.fall_distance = 0;
    }
    a.position = p.position;
    a.dimension = ctx.dimension();
    a.held = p.held;
    if (p.spectator) a.game_mode = 3;
    else if (a.game_mode == 3) a.game_mode = 1;
    if (!living::valid(a)) return std::unexpected(ErrorCode::out_of_bounds);
    ctx.player(p.player).avatar = std::move(a);
    return p;
}

Result<void> update(RuleContext& ctx, PlayerInventory& inv, PlayerAvatar& a, const CommandBody& body) {
    if (auto* m = std::get_if<PlayerMove>(&body))
        return player::move(ctx, inv, a, m->position, m->yaw, m->pitch, m->on_ground, m->sprinting);
    if (auto* m = std::get_if<PlayerMode>(&body)) {
        if (m->mode != 0 && m->mode != 1 && m->mode != 3) return std::unexpected(ErrorCode::invalid_argument);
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

bool valid_avatars(const WorldDump& state, bool players) {
    std::map<PlayerKey, const PlayerAvatar*> by_key;
    for (const auto& inv : state.players) {
        if (!inv.avatar) continue;
        if (!players || inv.player == PlayerKey{} || !living::valid(*inv.avatar) ||
            !by_key.emplace(inv.player, &*inv.avatar).second) return false;
    }
    if (!players) return true;
    for (const auto& level : state.levels) {
        for (const auto& p : level.presences) {
            auto it = by_key.find(p.player);
            if (it == by_key.end()) return false;
            const auto& a = *it->second;
            if (a.living.dead || a.position != p.position || a.dimension != level.dimension ||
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
           std::holds_alternative<PlayerRespawn>(b);
}

Result<PlayerPresence> apply_avatar(RuleContext& ctx, const CommandBody& body) {
    if (const auto* p = std::get_if<PlayerPresence>(&body)) return join(ctx, *p);
    if (!enabled(ctx)) return std::unexpected(ErrorCode::unknown_command);
    if (const auto* p = std::get_if<PlayerRespawn>(&body)) {
        if (ctx.dimension() != DimensionId::overworld) return std::unexpected(ErrorCode::not_usable);
        const auto* inv = ctx.peek_player(p->player);
        if (!inv || !inv->avatar || !inv->avatar->living.dead) return std::unexpected(ErrorCode::not_usable);
        PlayerAvatar fresh;
        fresh.position = p->position;
        fresh.game_mode = inv->avatar->game_mode;
        fresh.held = inv->avatar->held;
        if (!living::valid(fresh)) return std::unexpected(ErrorCode::out_of_bounds);
        ctx.player(p->player).avatar = fresh;
        return PlayerPresence{p->player, fresh.position, fresh.game_mode == 3, true, fresh.held};
    }
    if (const auto* p = std::get_if<PlayerResume>(&body)) {
        if (p->held > 8) return std::unexpected(ErrorCode::invalid_argument);
        const auto* inv = ctx.peek_player(p->player);
        if (!inv || !inv->avatar || inv->avatar->living.dead || inv->avatar->dimension != ctx.dimension())
            return std::unexpected(ErrorCode::not_usable);
        auto& a = ctx.player(p->player).avatar.value();
        a.held = p->held;
        return PlayerPresence{p->player, a.position, a.game_mode == 3, true, p->held};
    }
    PlayerKey key;
    if (const auto* m = std::get_if<PlayerMove>(&body)) key = m->player;
    else if (const auto* mode = std::get_if<PlayerMode>(&body)) key = mode->player;
    else if (const auto* h = std::get_if<PlayerHurt>(&body)) key = h->player;
    else if (const auto* e = std::get_if<PlayerEffect>(&body)) key = e->player;
    else return std::unexpected(ErrorCode::unknown_command);
    if (!ctx.presence_of(key)) return std::unexpected(ErrorCode::not_usable);
    auto& inv = ctx.player(key);
    auto& a = inv.avatar.value();
    if (auto r = update(ctx, inv, a, body); !r) return std::unexpected(r.error());
    if (a.living.dead) player_death(ctx, key, a);
    return PlayerPresence{key, a.position, a.game_mode == 3, !a.living.dead, a.held};
}

bool tick_avatars(RuleContext& ctx, std::map<PlayerKey, Presence>& players) {
    return std::erase_if(players, [&](const auto& entry) {
        auto& inv = ctx.player(entry.first);
        auto& a = inv.avatar.value();
        player::tick(ctx, inv, a);
        if (!a.living.dead) return false;
        player_death(ctx, entry.first, a);
        return true;
    }) != 0;
}
} // namespace circuit::gameplay
