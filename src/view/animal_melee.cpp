// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "../server/server_data.hpp"
#include <circuit/contracts/animal_strike.hpp>
#include <circuit/gameplay/animal.hpp>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace circuit::view {
using namespace contracts;

namespace {
std::optional<AnimalStrike> melee_result(const TraceRecord& result, const TraceRecord& sound) {
    return result.kind == TraceKind::endermite_hurt ? endermite_strike_data(result, sound)
                                                    : animal_strike_data(result, sound);
}
} // namespace

void EntityView::animal_animation(Target target, std::uint8_t animation, net::Outbox& out) const {
    const auto audience = subscribers_.find(target);
    if (audience == subscribers_.end()) return;
    for (auto viewer : audience->second)
        if (auto number = network_id(viewer, target)) out.send(viewer, wire_.animate(*number, animation));
}

void Sessions::melee_contact(std::span<const TraceRecord> records, const EntityView::Shooter& shooter,
                             net::Outbox& out, std::size_t& staged) {
    using enum TraceKind;
    const auto& start = records.front();
    auto key = start.key;
    if (key.phase != Phase::commands || key.seq == UINT32_MAX || records.size() < 3)
        throw std::logic_error("missing animal strike");
    ++key.seq;
    const auto hit = melee_result(records[1], records[2]);
    if (!hit || records[1].key != key || records[1].dimension != start.dimension || (hit->flags >> 32) > INT32_MAX)
        throw std::logic_error("invalid animal strike");
    const bool applied = hit->flags & strike::hit;
    if (applied != (records.size() > 3 && records[3].kind == animal_strike_motion))
        throw std::logic_error("unpaired melee motion");
    if (hit->flags & strike::sprint) {
        const auto who = online_.find({start.a, start.b});
        if (who != online_.end()) {
            const auto& p = players_.at(who->second);
            if (p.dimension == start.dimension) {
                const auto audience = nearby(p.position, 16, start.dimension);
                if (!audience.empty())
                    out.send(audience, out.share(wire_.player_sound(server::Wire::PlayerSound::attack_knockback,
                        p.position, 1, 1, static_cast<std::int64_t>(sound_seed_++))));
            }
        }
    }
    if (!applied) return;
    const auto& speed = records[3];
    auto next = records[2].key;
    const Vec3 impulse{bits_double(speed.a), bits_double(speed.b), bits_double(speed.c)};
    if (next.seq == UINT32_MAX || (++next.seq, speed.key != next) ||
        speed.dimension != start.dimension || speed.pos != records[1].pos ||
        !std::isfinite(impulse.x) || !std::isfinite(impulse.y) || !std::isfinite(impulse.z))
        throw std::logic_error("invalid melee motion");
    const auto& registry = config_.data ? config_.data->registries : *server::synced_registries(bundle_.protocol);
    const auto type = server::registry_index(registry, "minecraft:damage_type", "minecraft:player_attack");
    if (!type) throw std::logic_error("missing melee damage type");
    const bool fresh = hit->flags & strike::fresh;
    view_.animal_hit({start.dimension, hit->target}, &start, key.tick, !fresh, *type, shooter, out, staged, impulse);
    if (fresh) animal_pain(hit->species, hit->flags & strike::killed, hit->baby, hit->feet, start.dimension, out);
}

void Sessions::melee_finish(std::span<const TraceRecord> group, bool broken, net::Outbox& out) {
    using Sound = server::Wire::PlayerSound;
    using Particle = server::Wire::Particle;
    const auto& start = group.front();
    const auto level = start.dimension;
    const auto from = online_.find({start.a, start.b});
    if (from == online_.end()) return;
    const auto& actor = players_.at(from->second);
    if (actor.dimension != level) return;
    const auto primary = melee_result(group[1], group[2]).value();
    const bool mite = group[1].kind == TraceKind::endermite_hurt;
    const bool applied = primary.flags & strike::hit;
    const auto kind = !applied ? Sound::attack_nodamage :
        primary.flags & strike::sweep ? Sound::attack_sweep :
        primary.flags & strike::critical ? Sound::attack_crit :
        primary.flags & strike::strong ? Sound::attack_strong : Sound::attack_weak;
    const auto audience = nearby(actor.position, 16, level);
    if (!audience.empty()) out.send(audience, out.share(wire_.player_sound(
        kind, actor.position, 1, 1, static_cast<std::int64_t>(sound_seed_++))));
    if (!applied) return;
    if (primary.flags & strike::sweep) {
        const auto angle = actor.yaw * std::numbers::pi / 180.0;
        const Vec3 origin{actor.position.x - std::sin(angle), actor.position.y + 1.8F * .5,
                          actor.position.z + std::cos(angle)};
        out.send(nearby(origin, 32, level), out.share(wire_.particles(Particle::sweep_attack, origin,
                                                    {-std::sin(angle), 0, std::cos(angle)}, 0, 0)));
    }
    if (primary.flags & (strike::critical | strike::enchanted)) {
        if (mite) {
            if (primary.flags & strike::critical) view_.animal_animation({level, primary.target}, 4, out);
            if (primary.flags & strike::enchanted) view_.animal_animation({level, primary.target}, 5, out);
        } else if (auto number = view_.network_id(actor.id, {level, primary.target})) {
            if (primary.flags & strike::critical) out.send(actor.id, wire_.animate(*number, 4));
            if (primary.flags & strike::enchanted) out.send(actor.id, wire_.animate(*number, 5));
        }
    }
    if (broken) {
        const auto event = wire_.entity_event(actor.number, 47);
        out.send(actor.id, event);
        if (const auto seen = followers_.find(actor.id); seen != followers_.end())
            for (auto viewer : seen->second) out.send(viewer, event);
    }
    if (const auto count = static_cast<int>(primary.flags >> 32); count > 0) {
        auto center = primary.feet;
        const auto height = mite ? gameplay::entity_descriptor(gameplay::EntityKind::endermite)->height
                                 : gameplay::animal::dimensions(primary.species, primary.baby ? -1 : 0)->height;
        center.y += height * .5;
        out.send(nearby(center, 32, level), out.share(wire_.particles(Particle::damage_indicator, center,
                                                     {.1, 0, .1}, .2F, count)));
    }
}
} // namespace circuit::view
