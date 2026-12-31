// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "../server/server_data.hpp"
#include <circuit/contracts/animal_strike.hpp>
#include <circuit/gameplay/animal.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/fish.hpp>
#include <cmath>
#include <format>
#include <numbers>
#include <stdexcept>

namespace circuit::view {
using namespace contracts;

namespace {
std::optional<AnimalStrike> melee_result(const TraceRecord& result, const TraceRecord& sound) {
    if (result.kind == TraceKind::slime_hurt) return slime_strike_data(result, sound);
    if (strike::ground_species(result.kind) != GroundSpecies{}) return ground_strike_data(result, sound);
    if (result.kind == TraceKind::spider_hurt) return spider_strike_data(result, sound);
    if (result.kind == TraceKind::fish_hurt) return fish_strike_data(result, sound);
    if (result.kind == TraceKind::undead_variant_hurt) return undead_variant_strike_data(result, sound);
    if (result.kind == TraceKind::hostile_hurt) return hostile_strike_data(result, sound);
    return result.kind == TraceKind::endermite_hurt ? endermite_strike_data(result, sound)
                                                    : animal_strike_data(result, sound);
}
} // namespace

// Center the particles on the body's visible form, even when the hit
// coincides with a change in the next pufferfish stage.
float EntityView::fish_height(net::ConnId viewer, Target target, FishSpecies species) const {
    gameplay::FishPayload form{.variant = 1};
    if (network_id(viewer, target)) {
        const auto& body = observers_.at(slot(viewer)).candidates.at(target.second);
        if (body.walk) {
            if (species == FishSpecies::salmon) form.variant = body.walk->fish_size;
            if (species == FishSpecies::pufferfish) form.puff = body.walk->fish_size;
        }
    }
    return gameplay::fish::dimensions(gameplay::fish_kind(species), form).height;
}

void EntityView::animal_animation(Target target, std::uint8_t animation, net::Outbox& out) const {
    const auto audience = subscribers_.find(target);
    if (audience == subscribers_.end()) return;
    for (auto viewer : audience->second)
        if (auto number = network_id(viewer, target)) out.send(viewer, wire_.animate(*number, animation));
}

void Sessions::golem_sound(server::Wire::GolemSound cue, Vec3 at, DimensionId level, net::Outbox& out, float pitch) {
    const auto audience = nearby(at, 16, level);
    if (audience.empty()) return;
    const auto fixed = [](double n) { return static_cast<std::int32_t>(8 * n); };
    out.send(audience, out.share(wire_.golem_sound(cue, fixed(at.x), fixed(at.y), fixed(at.z), pitch,
                                                  static_cast<std::int64_t>(sound_seed_++))));
}

void Sessions::ground_pain(GroundSpecies species, float before, float after, bool silent, Vec3 at,
                           DimensionId level, net::Outbox& out, bool young) {
    if (silent) return;
    using Voice = server::Wire::HostileVoice;
    const bool guard = species == GroundSpecies::iron_golem;
    animal_pain({}, after == 0, young, at, level, out, guard ? Voice::iron_golem :
                species == GroundSpecies::horse ? Voice::horse :
                species == GroundSpecies::armor_stand ? Voice::armor_stand :
                species == GroundSpecies::camel ? Voice::camel :
                species == GroundSpecies::allay ? Voice::allay :
                species == GroundSpecies::hoglin ? Voice::hoglin :
                species == GroundSpecies::piglin ? Voice::piglin :
                species == GroundSpecies::piglin_brute ? Voice::piglin_brute :
                species == GroundSpecies::bat ? Voice::bat :
                species == GroundSpecies::parrot ? Voice::parrot :
                species == GroundSpecies::wolf ? Voice::wolf :
                species == GroundSpecies::ocelot ? Voice::ocelot :
                species == GroundSpecies::turtle ? Voice::turtle :
                species == GroundSpecies::squid ? Voice::squid :
                species == GroundSpecies::glow_squid ? Voice::glow_squid :
                species == GroundSpecies::dolphin ? Voice::dolphin :
                species == GroundSpecies::axolotl ? Voice::axolotl :
                species == GroundSpecies::frog ? Voice::frog :
                species == GroundSpecies::tadpole ? Voice::tadpole :
                species == GroundSpecies::bee ? Voice::bee :
                species == GroundSpecies::armadillo ? Voice::armadillo :
                species == GroundSpecies::goat ? Voice::goat :
                species == GroundSpecies::panda ? Voice::panda :
                species == GroundSpecies::fox ? Voice::fox :
                species == GroundSpecies::rabbit ? Voice::rabbit :
                species == GroundSpecies::polar_bear ? Voice::polar_bear :
                species == GroundSpecies::mooshroom ? Voice::mooshroom :
                species == GroundSpecies::sniffer ? Voice::sniffer :
                species == GroundSpecies::wandering_trader ? Voice::wandering_trader :
                species == GroundSpecies::wither ? Voice::wither :
                species == GroundSpecies::snow_golem ? Voice::snow_golem :
                species == GroundSpecies::shulker ? Voice::shulker :
                species == GroundSpecies::guardian ? Voice::guardian :
                species == GroundSpecies::elder_guardian ? Voice::elder_guardian :
                species == GroundSpecies::phantom ? Voice::phantom :
                species == GroundSpecies::giant ? Voice::giant :
                species == GroundSpecies::creaking ? Voice::creaking :
                species == GroundSpecies::pillager ? Voice::pillager :
                species == GroundSpecies::vindicator ? Voice::vindicator :
                species == GroundSpecies::evoker ? Voice::evoker :
                species == GroundSpecies::ravager ? Voice::ravager :
                species == GroundSpecies::vex ? Voice::vex :
                species == GroundSpecies::illusioner ? Voice::illusioner :
                species == GroundSpecies::donkey ? Voice::donkey :
                species == GroundSpecies::mule ? Voice::mule :
                species == GroundSpecies::skeleton_horse ? Voice::skeleton_horse :
                species == GroundSpecies::zombie_horse ? Voice::zombie_horse :
                species == GroundSpecies::llama ? Voice::llama :
                species == GroundSpecies::trader_llama ? Voice::trader_llama :
                species == GroundSpecies::happy_ghast ? (young ? Voice::ghastling : Voice::happy_ghast) :
                species == GroundSpecies::strider ? Voice::strider :
                species == GroundSpecies::zoglin ? Voice::zoglin :
                species == GroundSpecies::villager ? Voice::villager :
                species == GroundSpecies::zombie_villager ? Voice::zombie_villager :
                species == GroundSpecies::breeze ? Voice::breeze :
                species == GroundSpecies::witch ? Voice::witch :
                species == GroundSpecies::cat ? Voice::cat :
                species == GroundSpecies::blaze ? Voice::blaze :
                species == GroundSpecies::ghast ? Voice::ghast :
                species == GroundSpecies::warden ? Voice::warden :
                species == GroundSpecies::enderman ? Voice::enderman : Voice::silverfish);
    // Crossing several thresholds or dying in one hit still makes one crack.
    const auto stage = [](float hp) { return hp < 25 ? 3 : hp < 50 ? 2 : hp < 75 ? 1 : 0; };
    if (guard && stage(before) != stage(after)) golem_sound(server::Wire::GolemSound::crack, at, level, out);
}

void Sessions::melee_contact(std::span<const TraceRecord> records, const EntityView::Shooter& shooter,
                             net::Outbox& out, std::size_t& staged) {
    using enum TraceKind;
    const auto& start = records.front();
    auto key = start.key;
    // A Riptide collision in the avatar turn has no client admission.
    // Frozen turns and explicit attacks keep the normal command root.
    const bool reply = start.kind == player_thorns;
    const bool spin = !reply && key.phase == Phase::entities && !key.root && !start.c;
    if ((reply ? (key.phase != Phase::entities || !(start.a || start.b) || !start.c) :
                 !spin && key.phase != Phase::commands) || key.seq == UINT32_MAX || records.size() < 3)
        throw std::logic_error("missing animal strike");
    ++key.seq;
    const auto hit = melee_result(records[1], records[2]);
    if (!hit || records[1].key != key || records[1].dimension != start.dimension || (hit->flags >> 32) > INT32_MAX)
        throw std::logic_error(std::format("invalid animal strike: {}, result {:#x}", kind_name(records[1].kind),
                                           records[1].c & UINT32_MAX));
    const bool applied = hit->flags & strike::hit;
    if (applied != (records.size() > 3 && records[3].kind == animal_strike_motion))
        throw std::logic_error("unpaired melee motion");
    if (reply && (hit->target.value != start.c ||
                  (hit->flags & (strike::critical | strike::sprint | strike::sweep | strike::secondary | strike::mob_smash))))
        throw std::logic_error("invalid reflected melee contact");
    if (spin && (!(hit->flags & strike::strong) || (hit->flags & (strike::sweep | strike::secondary))))
        throw std::logic_error("invalid Riptide contact");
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
    const auto type = server::registry_index(registry, "minecraft:damage_type",
        reply ? "minecraft:thorns" : hit->flags & strike::mob_smash ? "minecraft:mace_smash" : "minecraft:player_attack");
    if (!type) throw std::logic_error("missing melee damage type");
    const bool fresh = hit->flags & strike::fresh;
    view_.animal_hit({start.dimension, hit->target}, &start, key.tick, !fresh, *type, shooter, out, staged, impulse);
    if (fresh && records[1].kind == fish_hurt) {
        using Sound = server::Wire::FishSound;
        if (!(hit->flags & strike::fish_silent))
            emit_fish_sound(strike::fish_species(hit->flags), hit->flags & strike::killed ? Sound::death : Sound::hurt,
                            hit->feet, start.dimension, out);
    } else if (fresh && records[1].kind == slime_hurt) {
        using Sound = server::Wire::SlimeSound;
        if (!(hit->flags & strike::ground_silent))
            slime_cue(hit->flags & strike::killed ? Sound::death : Sound::hurt,
                      strike::slime_size(hit->flags), hit->flags & strike::magma_cube, hit->feet, start.dimension, out);
    } else if (fresh && strike::ground_species(records[1].kind) != GroundSpecies{}) {
        ground_pain(strike::ground_species(records[1].kind), hit->before, hit->after,
                    hit->flags & strike::ground_silent, hit->feet, start.dimension, out, hit->baby);
    } else if (fresh && records[1].kind == spider_hurt) {
        if (!(hit->flags & strike::spider_silent))
            animal_pain({}, hit->flags & strike::killed, false, hit->feet, start.dimension, out,
                        server::Wire::HostileVoice::spider);
    } else if (fresh && records[1].kind == undead_variant_hurt) {
        if (!(hit->flags & strike::undead_silent))
            animal_pain({}, hit->flags & strike::killed, hit->baby, hit->feet, start.dimension, out,
                        variant_voice(hit->flags & strike::skeleton_mask));
    } else if (fresh && records[1].kind == hostile_hurt && (hit->flags & strike::creeper)) {
        if (!(hit->flags & strike::creeper_silent))
            animal_pain({}, hit->flags & strike::killed, false, hit->feet, start.dimension, out,
                        server::Wire::HostileVoice::creeper);
    } else if (fresh && !(records[1].kind == hostile_hurt && (hit->flags & strike::undead_silent))) {
        const auto voice = records[1].kind == hostile_hurt ?
            undead_voice(hit->flags & strike::drowned, hit->flags & strike::submerged,
                         strike::skeleton_species(hit->flags), hit->flags & strike::zombified_piglin) :
            server::Wire::HostileVoice::endermite;
        animal_pain(hit->species, hit->flags & strike::killed, hit->baby, hit->feet, start.dimension, out, voice);
    }
}

void Sessions::melee_finish(std::span<const TraceRecord> group, std::uint8_t broken_slot, net::Outbox& out) {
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
    const auto species = strike::ground_species(group[1].kind);
    const bool spider = group[1].kind == TraceKind::spider_hurt;
    const bool zombie = group[1].kind == TraceKind::hostile_hurt;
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
        if (mite || zombie || spider || group[1].kind == TraceKind::slime_hurt || species != GroundSpecies{}) {
            if (primary.flags & strike::critical) view_.animal_animation({level, primary.target}, 4, out);
            if (primary.flags & strike::enchanted) view_.animal_animation({level, primary.target}, 5, out);
        } else if (auto number = view_.network_id(actor.id, {level, primary.target})) {
            if (primary.flags & strike::critical) out.send(actor.id, wire_.animate(*number, 4));
            if (primary.flags & strike::enchanted) out.send(actor.id, wire_.animate(*number, 5));
        }
    }
    if (broken_slot) {
        const auto event = wire_.entity_event(actor.number, broken_slot == offhand_slot ? 48 : 47);
        out.send(actor.id, event);
        if (const auto seen = followers_.find(actor.id); seen != followers_.end())
            for (auto viewer : seen->second) out.send(viewer, event);
    }
    if (const auto count = static_cast<int>(primary.flags >> 32); count > 0) {
        auto center = primary.feet;
        const auto height = group[1].kind == TraceKind::fish_hurt ?
            view_.fish_height(actor.id, {level, primary.target}, strike::fish_species(primary.flags)) :
            group[1].kind == TraceKind::slime_hurt ? .52f * strike::slime_size(primary.flags) :
            species == GroundSpecies::iron_golem ? gameplay::entity_descriptor(gameplay::EntityKind::iron_golem)->height :
            species == GroundSpecies::breeze ? gameplay::entity_descriptor(gameplay::EntityKind::breeze)->height :
            species == GroundSpecies::witch ? gameplay::entity_descriptor(gameplay::EntityKind::witch)->height :
            species == GroundSpecies::cat ? gameplay::entity_descriptor(gameplay::EntityKind::cat)->height :
            equipped_species(species) ? gameplay::entity_descriptor(gameplay::equipped_entity(species))->height *
                (primary.baby ? (species == GroundSpecies::camel ? .45f :
                                 species == GroundSpecies::happy_ghast ? .2375f : .5f) : 1.f) :
            coded_species(species) ? (primary.baby ? .975f : 1.95f) :
            species == GroundSpecies::blaze ? gameplay::entity_descriptor(gameplay::EntityKind::blaze)->height :
            species == GroundSpecies::ghast ? gameplay::entity_descriptor(gameplay::EntityKind::ghast)->height :
            species == GroundSpecies::warden ? gameplay::entity_descriptor(gameplay::EntityKind::warden)->height :
            species == GroundSpecies::enderman ? gameplay::entity_descriptor(gameplay::EntityKind::enderman)->height :
            species == GroundSpecies::silverfish ? gameplay::entity_descriptor(gameplay::EntityKind::silverfish)->height :
            spider ? gameplay::entity_descriptor(primary.flags & strike::cave_spider ?
                gameplay::EntityKind::cave_spider : gameplay::EntityKind::spider)->height :
            mite ? gameplay::entity_descriptor(gameplay::EntityKind::endermite)->height :
            group[1].kind == TraceKind::undead_variant_hurt ?
                gameplay::entity_descriptor(primary.flags & strike::skeleton_mask ?
                    gameplay::EntityKind::wither_skeleton : gameplay::EntityKind::husk)->height * (primary.baby ? .5 : 1.) :
            zombie && (primary.flags & strike::creeper) ?
                gameplay::entity_descriptor(gameplay::EntityKind::creeper)->height :
            zombie && strike::skeleton_species(primary.flags) != SkeletonSpecies::none ?
                gameplay::entity_descriptor(gameplay::EntityKind::skeleton)->height :
            zombie ? gameplay::entity_descriptor(gameplay::EntityKind::zombie)->height * (primary.baby ? .5 : 1.) :
            gameplay::animal::dimensions(primary.species, primary.baby ? -1 : 0)->height;
        center.y += height * .5;
        out.send(nearby(center, 32, level), out.share(wire_.particles(Particle::damage_indicator, center,
                                                     {.1, 0, .1}, .2F, count)));
    }
}
} // namespace circuit::view
