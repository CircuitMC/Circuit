// SPDX-License-Identifier: AGPL-3.0-only
#include "sniffers.hpp"
#include "entity_bearing.hpp"
#include "internal.hpp"
#include "mob_reward.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/random_sequence.hpp>
#include <algorithm>
#include <bit>
#include <cmath>

namespace circuit::gameplay::detail::sniffers {
using namespace contracts;
using wildlife::Sniffer;

namespace {
const Sniffer& read(const Entity& e) { return wildlife::as<Sniffer>(e.mob().equipped().profile); }

int draw(Entity& e, int bound) {
    auto random = own_random(e);
    const auto n = random.next_int(bound);
    keep_random(e,random);
    return n;
}

void transition(RuleContext& ctx, Entity& actor, Sniffer& s, std::uint8_t state, int turns) {
    s.remaining = static_cast<std::uint16_t>(turns);
    s.release = 0;
    s.state = state;
    if (state < Sniffer::searching) s.goal = {};
    if (!state || actor.mob().silent) return;
    constexpr TraceKind events[]{TraceKind::sniffer_happy, TraceKind::sniffer_scent, TraceKind::sniffer_sniff,
                                 TraceKind::sniffer_search, TraceKind::sniffer_dig, TraceKind::sniffer_rise};
    ctx.record(events[state-1],block_of(actor.position),actor.id.value);
}

bool usable(RuleContext& ctx, const Sniffer& s, BlockPos ground) {
    const auto* game = ctx.data();
    if (!game || !within_border(ground) || !ctx.world().contains_y(ground.y) ||
        !ctx.world().contains_y(ground.y+2)) return false;
    if (std::ranges::find(s.explored,VillageSite{ctx.dimension(),ground}) != s.explored.end()) return false;
    const auto state = ctx.block(ground);
    if (state.is_unloaded()) return false;
    const auto physical = physics::registry_state_of(state);
    if (!physical) return false;
    const auto type = registry::block_of(*physical);
    const auto tag = game->block_tags.find("minecraft:sniffer_diggable_block");
    if (!type || tag == game->block_tags.end() || !std::ranges::binary_search(tag->second,*type)) return false;
    for (int h : {1,2}) {
        const auto space = ctx.block({ground.x,ground.y+h,ground.z});
        if (space.is_unloaded() || has_collision(space) || holds_water_fluid(space) || is_lava(space)) return false;
    }
    return true;
}

std::optional<BlockPos> choose(RuleContext& ctx, Entity& actor, const Sniffer& s) {
    const auto origin = block_of(actor.position);
    for (int radius : {10, 8, 6, 4, 2}) {
        for (unsigned attempt = 0; attempt < 3; ++attempt) {
            const int x = draw(actor,2*radius+1)-radius;
            const int z = draw(actor,2*radius+1)-radius;
            if (x*x+z*z < 4) continue;
            for (int h : {-1,0,-2}) {
                const BlockPos p{origin.x+x,origin.y+h,origin.z+z};
                if (usable(ctx,s,p)) return p;
            }
        }
    }
    return {};
}

Vec3 above(BlockPos p) { return {p.x+.5,p.y+1.,p.z+.5}; }

bool beside(const Entity& actor, Vec3 goal) {
    const auto p = actor.position;
    return std::abs(p.y-goal.y) <= 1. && std::hypot(p.x-goal.x,p.z-goal.z) <= 2.5;
}

bool release(RuleContext& ctx, Entity& actor, BlockPos p) {
    static const std::string name{"minecraft:gameplay/sniffer_digging"};
    constexpr SequenceIdHash hash{0x20bd0d779a2856fcULL,0x491767dc04f0109aULL};
    mob_loot::Reward reward;
    if (const auto* table = mob_loot::reward_table(ctx, name)) {
        auto preview = mob_loot::reward(ctx, actor, *table);
        if (!preview || (!preview->drops.stacks.empty() && !ctx.can_spawn_linked(preview->drops.stacks.size()))) return false;
        reward = std::move(*preview);
    } else {
        if (!ctx.can_spawn_linked(1)) return false;
        auto& sequence = ctx.random_sequence(name,hash);
        const auto item = sequence.next_int(2) ? items::pitcher_pod : items::torchflower_seeds;
        reward.drops.stacks.push_back({item,1});
    }
    reward.publish(ctx);
    if (!actor.mob().silent) ctx.record(TraceKind::sniffer_drop,p,actor.id.value);
    auto random = own_random(actor);
    const auto id = actor.id;
    for (const auto& stack : reward.drops.stacks) {
        const Vec3 velocity{(random.next_double()-.5)*.2,.2,(random.next_double()-.5)*.2};
        keep_random(*ctx.entity(id),random);
        spawn_dropped(ctx,p,above(p),velocity,stack,10);
    }
    return true;
}
} // namespace

bool still(const Entity& e) {
    if (e.kind != EntityKind::sniffer) return false;
    const auto state = read(e).state;
    return state && state != Sniffer::searching;
}

std::optional<Vec3> approach(const Entity& e) {
    const auto& s = read(e);
    if (s.state == Sniffer::searching) return above(s.goal);
    if (s.state != Sniffer::idle) return e.position;
    return {};
}

void advance(RuleContext& ctx, Entity& actor) {
    auto& m = actor.mob();
    if (!m.health || m.no_ai) return;
    auto& a = m.edit_equipped();
    auto& s = wildlife::as<Sniffer>(a.profile);
    if (s.cooldown >= 0) --s.cooldown;
    const auto stop = [&](int delay) { transition(ctx,actor,s,Sniffer::idle,delay); };
    if (a.profile.love || a.hit_window || ctx.vehicle_of(actor.id).value ||
        water_at(ctx,entity_box(actor)).inside) {
        stop(20);
        return;
    }
    const bool finished = !s.remaining || !--s.remaining;
    switch (s.state) {
    case Sniffer::idle:
        if (!finished || !actor.on_ground) return;
        if (!a.profile.young() && s.cooldown < 0 && !draw(actor,3))
            transition(ctx,actor,s,Sniffer::sniffing,40+draw(actor,41));
        else if (draw(actor,2)) transition(ctx,actor,s,Sniffer::scenting,40+draw(actor,41));
        else stop(20+draw(actor,41));
        return;
    case Sniffer::sniffing:
        if (finished) {
            if (auto where = choose(ctx,actor,s)) {
                s.goal = *where;
                transition(ctx,actor,s,Sniffer::searching,600);
            } else stop(40);
        }
        return;
    case Sniffer::searching: {
        if (finished || !usable(ctx,s,s.goal)) return stop(20);
        const auto point = above(s.goal);
        const auto x = point.x-actor.position.x, z = point.z-actor.position.z;
        if (x || z) m.head_yaw = arrow_angle(x,z)-90.f;
        if (!actor.on_ground || !beside(actor,point)) return;
        m.yaw = m.head_yaw;
        transition(ctx,actor,s,Sniffer::digging,160+draw(actor,21));
        s.release = 120;
        s.drop_at = std::bit_cast<std::int32_t>(actor.tick_count + 1u + s.release);
        return;
    }
    case Sniffer::digging:
        if (!beside(actor,above(s.goal)) || !usable(ctx,s,s.goal)) return stop(20);
        if (s.release && !--s.release) {
            // Digging is a gift. Both permission and mob loot can be off.
            if (!ctx.final_ids() || !release(ctx,actor,s.goal)) {
                s.release = 1;
                ++s.remaining;
                s.drop_at = std::bit_cast<std::int32_t>(actor.tick_count + 2u);
                return;
            }
            return;
        }
        if (finished) {
            s.cooldown = 9600;
            transition(ctx,actor,s,Sniffer::rising,40);
        }
        return;
    case Sniffer::rising:
        if (finished) {
            if (s.explored.size() == Sniffer::limit) s.explored.pop_back();
            s.explored.insert(s.explored.begin(),VillageSite{ctx.dimension(),s.goal});
            transition(ctx,actor,s,Sniffer::happy,40+draw(actor,61));
        }
        return;
    default:
        if (finished) stop(10);
        return;
    }
}

} // namespace circuit::gameplay::detail::sniffers
