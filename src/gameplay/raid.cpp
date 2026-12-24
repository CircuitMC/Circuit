// SPDX-License-Identifier: AGPL-3.0-only
#include "raid.hpp"
#include "statistics.hpp"
#include "village_range.hpp"
#include <circuit/gameplay/living.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail::raids {
using namespace contracts;
namespace {
double distance2(BlockPos a, BlockPos b) {
    const auto x = double(a.x)-b.x, y = double(a.y)-b.y, z = double(a.z)-b.z;
    return x*x + y*y + z*z;
}
BlockPos center(BlockPos near, const std::vector<BlockPos>& sites) {
    double x{}, y{}, z{}, n{};
    for (const auto& p : sites) {
        if (distance2(near, p) > 64 * 64) continue;
        x += p.x;
        y += p.y;
        z += p.z;
        ++n;
    }
    return n ? block_of(Vec3{x/n, y/n, z/n}) : near;
}
PlayerKey identity(const Entity& e) {
    const auto [high, low] = e.uuid;
    return {high, low};
}
// Whether a raid began, or one under way took the omen.
bool start(RuleContext& ctx, RaidLevel& l, BlockPos origin, int amplifier) {
    const auto pos = center(origin, village::occupied(ctx, origin, 64));
    auto* r = at(l, pos);
    if (!r) {
        if (l.last_id == INT32_MAX || l.events.size() == UINT16_MAX) return false;
        r = &l.events.emplace_back();
        r->id = ++l.last_id;
        r->center = pos;
        const auto mode = ctx.difficulty();
        r->waves = mode == 1 ? 3 : mode == 2 ? 5 : 7;
    }
    if (r->status != RaidStatus::ongoing || r->omen >= 5) return false;
    r->omen = static_cast<std::uint8_t>(std::min<int>(5, r->omen + 1 + std::clamp(amplifier, 0, 4)));
    ctx.record(TraceKind::raid_open, r->center, r->id, r->omen, r->waves);
    return true;
}
} // namespace

RaidLevel* level(RuleContext& ctx) {
    auto* state = ctx.raid_state();
    if (!state || ctx.dimension() == DimensionId::the_nether) return nullptr;
    return &state->levels[ctx.dimension() == DimensionId::the_end];
}

Raid* at(RaidLevel& l, BlockPos p) {
    Raid* best{};
    auto d = 96. * 96.;
    for (auto& raid : l.events) {
        if (!raid.active || raid.status == RaidStatus::stopped) continue;
        const auto next = distance2(raid.center, p);
        if (next < d) { best = &raid; d = next; }
    }
    return best;
}

Raid* joined(RuleContext& ctx, const Entity& actor) {
    if (!raider(actor.kind) && actor.kind != EntityKind::witch) return nullptr;
    auto* l = level(ctx);
    if (l) for (auto& r : l->events)
        if (std::ranges::find(r.members, identity(actor), &RaidMember::uuid) != r.members.end()) return &r;
    return nullptr;
}

void omens(RuleContext& ctx, RaidState& state, RaidLevel* l, const Presence& player) {
    const auto* inv = ctx.peek_player(player.player);
    if (!inv || !inv->avatar) return;
    const auto& a = *inv->avatar;
    auto it = std::ranges::find(state.marks, player.player, &RaidMark::player);
    const auto& list = a.living.effects;
    const auto effect = std::ranges::find(list, 34, &effects::Effect::id);
    const bool allowed = l && !a.living.dead && !player.spectator && a.game_mode != 3 && ctx.difficulty();
    if (it != state.marks.end()) {
        if (!allowed || it->dimension != ctx.dimension() || effect == list.end()) state.marks.erase(it);
        else {
            if (effect->levels.front().duration == 1) {
                const auto origin = it->origin;
                state.marks.erase(it);
                // The omen changes and runs out under disableRaids as well.
                if (!ctx.game_rule("disableRaids") && start(ctx, *l, origin, effect->levels.front().amplifier)) {
                    statistics::award(ctx, ctx.player(player.player), "minecraft:raid_trigger");
                    ctx.credit(player.player, {.trigger = "minecraft:voluntary_exile"});
                }
            }
            return;
        }
    }
    if (!allowed || effect != list.end() || state.marks.size() == UINT16_MAX) return;
    const auto bad = living::amplifier(a.living, 30);
    if (!bad) return;
    const auto p = block_of(player.position);
    if (!village::nearby(ctx, p)) return;
    const auto* current = at(*l, p);
    if (current && (current->omen >= 5 || current->status != RaidStatus::ongoing)) return;
    auto& life = ctx.player(player.player).avatar->living;
    std::erase_if(life.effects, [](const auto& e) { return e.id == 30; });
    living::give(life, 34, {*bad, 600, false, false, true});
    state.marks.push_back({player.player, p, ctx.dimension()});
    ctx.record(TraceKind::raid_conversion, p, player.player.hi, player.player.lo, *bad);
}

void credit(RuleContext& ctx, const Entity& actor, PlayerKey owner) {
    if (owner == PlayerKey{}) return;
    auto* r = joined(ctx, actor);
    if (r && r->status == RaidStatus::ongoing && r->heroes.size() < UINT16_MAX &&
        std::ranges::find(r->heroes, owner) == r->heroes.end()) r->heroes.push_back(owner);
}

void leave(Entity& actor) {
    if (raider(actor.kind)) {
        auto& data = std::get<RaiderData>(actor.mob().edit_equipped().profile.data);
        data.raid = 0;
        data.wave = 0;
    }
}
} // namespace circuit::gameplay::detail::raids
