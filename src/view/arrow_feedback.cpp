#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/context.hpp>
// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar.hpp"
#include <circuit/contracts/conduit_event.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/contracts/animal_health.hpp>
#include <circuit/contracts/creeper_event.hpp>
#include <circuit/contracts/cart_event.hpp>
#include "sessions.hpp"
#include "hatching.hpp"
#include "../server/server_data.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace circuit::view {
using namespace contracts;

void EntityView::animal_hit(Target target, const TraceRecord* direct, Tick tick, bool guarded,
                            std::int32_t type, const Shooter& shooter, net::Outbox& out, std::size_t& staged,
                            std::optional<Vec3> melee_velocity, bool thrown, std::optional<Vec3> origin) {
    if (!portal_view_) return;
    const bool melee = direct && (direct->kind == TraceKind::player_attack || direct->kind == TraceKind::player_thorns);
    if (direct && !thrown && (direct->kind == TraceKind::player_arrow_source ||
                              direct->kind == TraceKind::skeleton_arrow_source)) {
        // This counter belongs to the live body, even between subscriptions.
        // Several arrows in the first turn share one countdown.
        auto& arrows = embedded_[target];
        if (arrows.count < std::numeric_limits<std::int32_t>::max()) ++arrows.count;
        if (!arrows.due || arrows.started == tick) {
            if (arrows.due) expiry_.erase({arrows.due, target});
            arrows.started = tick;
            arrows.due = tick + AvatarView::arrow_lifetime(arrows.count) + 1;
            expiry_.emplace(arrows.due, target);
        }
    }
    const auto audience = subscribers_.find(target);
    if (audience == subscribers_.end()) return;
    for (auto peer : audience->second) {
        const auto id = network_id(peer, target);
        if (!id) continue;
        auto& c = observers_.at(slot(peer)).candidates.at(target.second);
        if (c.animal == AnimalState::none) continue;
        if (!c.wound) c.wound = std::make_unique<Wound>();
        auto& update = *c.wound;
        if (direct) update.melee_velocity = melee_velocity;
        update.direct |= direct != nullptr;
        update.thrown |= thrown;
        update.fresh |= !guarded;
        update.hit = true;
        // A stronger hit during protection can add damage and an arrow
        // without another hurt notification or a new knockback.
        if (guarded) continue;
        const bool contact = direct && (direct->kind == TraceKind::pufferfish_mob_source ||
                                        direct->kind == TraceKind::mob_melee_source);
        const bool blast = direct && creeper_event::mob_blast(direct->kind);
        const bool ball = direct && (fireball_event::source(direct->kind) || wind_event::source(direct->kind));
        const bool mob_shot = direct && (contact || blast || (ball && !fireball_event::player(direct->kind) && direct->kind != TraceKind::player_wind_source) ||
                                         direct->kind == TraceKind::witch_splash_source || direct->kind == TraceKind::snowball_mob_source ||
                                         direct->kind == TraceKind::fang_strike ||
                                          direct->kind == TraceKind::drowned_trident_source ||
                                         direct->kind == TraceKind::skeleton_arrow_source);
        const bool crystal = direct && direct->kind == TraceKind::crystal_blast_source;
        const bool cart = direct && (direct->kind == TraceKind::cart_blast_source ||
                                     direct->kind == TraceKind::player_cart_blast_source);
        const auto cause = cart && direct->kind == TraceKind::cart_blast_source ?
            (direct->b ? network_id(peer, {target.first, {direct->b}}).value_or(-1) : -1) :
            crystal || cart ? (shooter && (direct->b || direct->c) ?
            shooter(peer, {direct->b, direct->c}).value_or(-1) : -1) : mob_shot ?
            network_id(peer, {target.first, {direct->a}}).value_or(-1) :
            direct && shooter && (direct->a || direct->b) ? shooter(peer, {direct->a, direct->b}).value_or(-1) : -1;
        const auto source = direct && direct->kind == TraceKind::fang_strike && !direct->a ? -1 :
                            cart ? blast_number(peer, {target.first, {direct->a}}) :
            crystal ? crystal_number(peer) : melee || contact || blast ? cause :
            direct ? network_id(peer, {target.first, {direct->c}}).value_or(-1) : -1;
        const bool self = ball && direct->kind == TraceKind::fireball_source && !direct->a;
        out.send(peer, wire_.damage_event(*id, type, self ? source : cause, source, origin));
        if (++staged == 4096) {
            out.flush();
            staged = 0;
        }
    }
}

void Sessions::animal_arrow_feedback(const runtime::Engine& engine, std::span<const TraceRecord> group, const EntityView::Shooter& shooter,
                                      net::Outbox& out, std::size_t& staged) {
    using enum TraceKind;
    const bool core = group.front().kind == conduit_sound;
    if (core) {
        if (group.size() < 3 || !conduit_event::strike(group[0], group[1], group[2]))
            throw std::logic_error("unlinked conduit attack");
        group = group.subspan(1);
    }
    const auto* ward = group.front().kind == warden_attack || group.front().kind == warden_sonic
        ? &group.front() : nullptr;
    if (ward) {
        if (group.size() < 4 || group[2].kind != mob_melee_source)
            throw std::logic_error("missing warden impact");
        group = group.subspan(1);
    }
    const auto& location = group.front();
    const auto flags = static_cast<std::uint32_t>(location.c);
    const auto species = static_cast<AnimalSpecies>(flags & 255U);
    const auto death = (flags & 256U) != 0;
    const auto young = (flags & 512U) != 0;
    const auto guarded = (flags & 1024U) != 0;
    auto key = location.key;
    const auto adjacent = [&](const TraceRecord& next) {
        ++key.seq;
        return next.key == key && next.dimension == location.dimension;
    };
    const bool zombie = flags & animal_arrow_event::zombie;
    const bool spider = animal_arrow_event::is_spider(flags);
    const auto ground = animal_arrow_event::ground_species(flags);
    const auto fish = spider || ground != GroundSpecies{} ? FishSpecies::none : animal_arrow_event::fish_species(flags);
    const bool hostile = species == AnimalSpecies{};
    const bool crystal = group.size() >= 2 && group[1].kind == crystal_blast_source;
    if ((!crystal && !core && key.phase != Phase::entities && key.phase != Phase::commands && key.phase != Phase::block_ticks) || !location.a || (hostile ? (young && !zombie && !coded_species(ground)) : species < AnimalSpecies::chicken) ||
        species > AnimalSpecies::pig || group.size() < 2 || !adjacent(group[1]) ||
        !animal_arrow_event::valid_source(group[1].kind, flags))
        throw std::logic_error("invalid animal injury origin");
    const bool wind = wind_event::source(group[1].kind);
    const bool ball = wind || fireball_event::source(group[1].kind);
    const bool jaw = group[1].kind == fang_strike || group[1].kind == fang_hurt;
    const bool splash = jaw || group[1].kind == player_splash_source || group[1].kind == witch_splash_source ||
                        fireball_event::cloud(group[1].kind);
    const bool piercing = group[1].kind == piercing_arrow_source;
    const bool fireworks = group[1].kind == firework_damage_source;
    const bool trident = group[1].kind == trident_damage_source || group[1].kind == drowned_trident_source;
    const bool skeleton = group[1].kind == skeleton_arrow_source;
    const bool golem = group[1].kind == snowball_mob_source;
    const bool sting = group[1].kind == pufferfish_mob_source;
    const bool contact = group[1].kind == mob_melee_source;
    const bool cart = group[1].kind == cart_blast_source || group[1].kind == player_cart_blast_source;
    const bool blast = crystal || cart || creeper_event::mob_blast(group[1].kind);
    const auto* direct = ball || splash || fireworks || trident || piercing || skeleton || golem || sting || contact || blast ||
                         group[1].kind == player_arrow_source ? &group[1] : nullptr;
    const bool bad_source = wind ? !wind_event::valid(*direct) || direct->c == location.a :
                            ball ? !fireball_event::valid(*direct) || direct->c == location.a :
                            crystal ? !view_.crystal_source(*direct) || direct->a == location.a :
                            cart ? !cart_event::victim(*direct) || direct->a == location.a :
                            blast ? !creeper_event::valid_mob_blast(*direct) || direct->a == location.a :
                            contact ? group.size() < 3 || !mob_melee_group(location, *direct, group[2], ward) :
                            sting ? !direct->a || direct->a != key.root || direct->a == location.a || direct->b || direct->c :
                            direct && (!direct->c || direct->c != key.root);
    if (direct && (bad_source || group.size() < 3 || !adjacent(group[2]) ||
                   ((direct->kind == drowned_trident_source || skeleton || golem || direct->kind == witch_splash_source ||
                     direct->kind == fang_strike) && direct->b) ||
                   (direct->kind == fang_hurt && !(direct->a || direct->b)) ||
                   ((direct->kind == witch_splash_source || direct->kind == fang_strike || golem) &&
                    (direct->a == direct->c || direct->a == location.a)) ||
                   (splash ? group[2].kind != animal_splash_hurt :
                    slime_species(ground) ? group[2].kind != slime_projectile_hurt :
                    ground == GroundSpecies::iron_golem ? group[2].kind != iron_golem_projectile_hurt :
                    (coded_species(ground) || airborne_species(ground) || resident_species(ground) || ground == GroundSpecies::breeze) ? strike::ground_species(group[2].kind) != ground :
                    ground == GroundSpecies::warden ? group[2].kind != warden_projectile_hurt :
                    ground == GroundSpecies::enderman ? group[2].kind != enderman_projectile_hurt :
                    ground == GroundSpecies::silverfish ? group[2].kind != silverfish_projectile_hurt :
                    spider ? group[2].kind != spider_projectile_hurt :
                    fish != FishSpecies::none ? group[2].kind != fish_projectile_hurt :
                    animal_arrow_event::is_variant(flags) ? group[2].kind != undead_variant_projectile_hurt :
                    zombie ? group[2].kind != hostile_projectile_hurt :
                    hostile ? group[2].kind != endermite_projectile_hurt :
                           group[2].kind != animal_arrow_hurt && (ball || fireworks || trident || skeleton || blast || group[2].kind != animal_snowball_hit))))
        throw std::logic_error("invalid animal projectile source");
    // A resisted arrow and a thrown egg can both leave health
    // unchanged. Only the thrown contact has a separate impact tail.
    const bool resisted = flags & animal_arrow_event::resisted;
    // A snowball hurts a blaze. Drops from a lethal contact may
    // intervene before the burst, always under the same projectile root.
    bool snow{};
    if (ground == GroundSpecies::blaze && direct && (golem || direct->kind == player_arrow_source)) {
        auto tail = key;
        for (const auto& event : group.subspan(3)) {
            if (tail.seq == UINT32_MAX) break;
            ++tail.seq;
            if (event.key != tail || event.dimension != location.dimension) break;
            if (event.kind != snowball_hit) continue;
            if (event.a != key.root || std::uint32_t(event.c) != 1)
                throw std::logic_error("unlinked blaze snowball");
            snow = true;
            break;
        }
    }
    const bool thrown = direct && !snow && !ball && !splash && !fireworks && !trident && !skeleton && !sting && !contact && !blast &&
        (hostile ? !resisted && group[2].b == group[2].c : group[2].kind == animal_snowball_hit);
    if (thrown) {
        if (piercing || resisted || guarded || death || group.size() < 4 || !adjacent(group[3]))
            throw std::logic_error("invalid projectile contact");
        const auto tail = group.subspan(3);
        const auto& hit = tail.front().kind == egg_hatched ? tail[hatch_impact(tail, bundle_.protocol)] : tail.front();
        // Pearl impacts carry the owner's UUID instead of a target category.
        const bool linked = hit.kind == pearl_hit ? hit.b == direct->a && hit.c == direct->b :
            (hit.kind == snowball_hit || hit.kind == egg_hit) && std::uint32_t(hit.c) == 1;
        if (!linked || hit.a != key.root) throw std::logic_error("unlinked projectile contact");
    }
    const auto& wound = group[direct ? 2 : 1];
    const auto read_health = [&](std::uint64_t encoded) {
        if (ground != GroundSpecies{}) return read_ground_health(ground, encoded);
        return zombie ? read_hostile_health(encoded) : read_animal_health(encoded);
    };
    const auto before = read_health(wound.c);
    const auto after = read_health(wound.b);
    // Lightning damage belongs to the bolt's turn.
    const bool lightning = wound.kind == animal_environment_hurt &&
        animal_arrow_event::environment(flags) == animal_arrow_event::Environment::lightning_bolt;
    const auto commanded = [&] {
        if (command_wound_) return true;
        const auto cart = key.root ? engine.entity(location.dimension, {key.root}) : std::nullopt;
        return cart && cart->kind == gameplay::EntityKind::minecart && cart->minecart().load.type() == gameplay::CartType::command;
    };
    if (wound.a != location.a || wound.pos != location.pos ||
        // A command wounds from its own root, that of a command block or
        // command minecart included.
        (key.phase == Phase::entities && !commanded() && (lightning ? !key.root || key.root == wound.a : !core && !direct && key.root != wound.a)) ||
        !before || !after || !*before || *after > *before || (fish != FishSpecies::none && *before > 3) ||
        (spider && *before > (animal_arrow_event::is_cave_spider(flags) ? 12.f : 16.f)) ||
        // A rocket at exactly five blocks can deliver a zero-damage hit.
        (snow && *before - *after > 3.00001f) ||
        // The shell of a rolled armadillo or the armor of a wolf can take the
        // whole wound, and the excess over a protected one can be too small
        // for the health to show.
        (thrown || resisted ? *after != *before : !fireworks && !guarded && ground != GroundSpecies::armadillo &&
                                                  ground != GroundSpecies::wolf && *after == *before) ||
        death != (*after == 0))
        throw std::logic_error("invalid arrow wound");
    const auto environmental = [&] {
        using enum animal_arrow_event::Environment;
        switch (animal_arrow_event::environment(flags)) {
        case drown: return "minecraft:drown";
        case in_wall: return "minecraft:in_wall";
        case cactus: return "minecraft:cactus";
        case hot_floor: return "minecraft:hot_floor";
        case in_fire: return "minecraft:in_fire";
        case campfire: return "minecraft:campfire";
        case freeze: return "minecraft:freeze";
        case sweet_berry_bush: return "minecraft:sweet_berry_bush";
        case lightning_bolt: return "minecraft:lightning_bolt";
        case starve: return "minecraft:starve";
        case dry_out: return "minecraft:dry_out";
        case generic: return "minecraft:generic";
        case named:
            if (!command_wound_) break;
            return gameplay::player::damage_type(command_wound_->type).data();
        }
        throw std::logic_error("invalid environmental source");
    };
    const auto name = direct && fireball_event::skull(direct->kind) ?
                          (direct->a || direct->b ? "minecraft:wither_skull" : "minecraft:magic") :
                      direct && fireball_event::bullet(direct->kind) ? "minecraft:mob_projectile" :
                      direct && fireball_event::spit(direct->kind) ? "minecraft:spit" :
                      wind ? "minecraft:wind_charge" : ball && !splash ?
        (fireball_event::blast(direct->kind) ?
            (direct->a || direct->b ? "minecraft:player_explosion" : "minecraft:explosion") :
            (direct->a || direct->b ? "minecraft:fireball" : "minecraft:unattributed_fireball")) :
        (crystal || cart) && !direct->b && !direct->c ? "minecraft:explosion" :
                      blast ? "minecraft:player_explosion" :
        contact && direct->c ? "minecraft:sonic_boom" :
        sting || contact ? "minecraft:mob_attack" : trident ? "minecraft:trident" : fireworks ? "minecraft:fireworks" :
        jaw && direct->kind == fang_strike && !direct->a ? "minecraft:magic" :
        splash ? "minecraft:indirect_magic" : thrown || snow ? "minecraft:thrown" : direct ? "minecraft:arrow" :
        wound.kind == animal_environment_hurt ? environmental() :
        wound.kind == animal_lava_hurt ? "minecraft:lava" :
        wound.kind == animal_arrow_burn ? "minecraft:on_fire" :
        flags & animal_arrow_event::wither ? "minecraft:wither" : "minecraft:magic";
    const auto& registry = config_.data ? config_.data->registries : *server::synced_registries(bundle_.protocol);
    const auto type = server::registry_index(registry, "minecraft:damage_type", name);
    if (!type) throw std::logic_error("missing animal damage type");
    view_.animal_hit({location.dimension, {wound.a}}, direct, key.tick, guarded, *type, shooter, out, staged, {}, thrown || snow,
                     command_wound_ ? command_wound_->origin : std::nullopt);
    if (guarded) return;

    const auto coord = [](std::uint64_t word) { return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(word)); };
    const auto x = coord(location.b >> 32), y = coord(location.c >> 32), z = coord(location.b);
    if (slime_species(ground)) {
        const bool small = flags & animal_arrow_event::small_slime;
        auto body = engine.entity(location.dimension, {location.a});
        if (!body) body = engine.appearance(location.dimension, {location.a});
        if (body && (gameplay::ground_species(body->kind) != ground || (body->mob().slime.size == 1) != small))
            throw std::logic_error("inconsistent slime projectile victim");
        if (!(flags & animal_arrow_event::ground_silent)) {
            using Sound = server::Wire::SlimeSound;
            slime_cue(death ? Sound::death : Sound::hurt, body ? body->mob().slime.size : small ? 1 : 2,
                      ground == GroundSpecies::magma_cube, {x / 8., y / 8., z / 8.}, location.dimension, out);
        }
        return;
    }
    if (ground != GroundSpecies{}) {
        ground_pain(ground, *before, *after, flags & animal_arrow_event::ground_silent,
                    {x / 8., y / 8., z / 8.}, location.dimension, out, young);
        return;
    }
    if (fish != FishSpecies::none) {
        using Sound = server::Wire::FishSound;
        if (!(flags & animal_arrow_event::fish_silent))
            emit_fish_sound(fish, death ? Sound::death : Sound::hurt,
                            {x / 8., y / 8., z / 8.}, location.dimension, out);
        return;
    }
    if (spider) {
        if (!(flags & animal_arrow_event::spider_silent))
            animal_pain({}, death, false, {x / 8., y / 8., z / 8.}, location.dimension, out,
                        server::Wire::HostileVoice::spider);
        return;
    }
    if (flags & (animal_arrow_event::creeper_silent | animal_arrow_event::undead_silent)) return;
    const auto voice = animal_arrow_event::is_variant(flags) ? variant_voice(flags & animal_arrow_event::skeleton_mask) :
        flags & animal_arrow_event::creeper ? server::Wire::HostileVoice::creeper : zombie ?
        undead_voice(flags & animal_arrow_event::drowned, flags & animal_arrow_event::submerged,
                     animal_arrow_event::skeleton_species(flags), flags & animal_arrow_event::zombified_piglin) :
        server::Wire::HostileVoice::endermite;
    animal_pain(species, death, young, {x / 8., y / 8., z / 8.}, location.dimension, out, voice);
}

namespace {
// One presentation stream per session collection. All listeners hear
// the same pitch and seed without consuming simulation randomness.
std::uint64_t sound_random(std::uint64_t& state) {
    auto n = (state += 0x9e3779b97f4a7c15ULL);
    n = (n ^ (n >> 30)) * 0xbf58476d1ce4e5b9ULL;
    n = (n ^ (n >> 27)) * 0x94d049bb133111ebULL;
    return n ^ (n >> 31);
}

float animal_pitch(std::uint64_t& state, bool young = false) {
    const auto bits = sound_random(state);
    const auto high = static_cast<float>(bits >> 40) * 0x1p-24F;
    const auto low = static_cast<float>(bits & 0xffffffU) * 0x1p-24F;
    return (young ? 1.5F : 1.F) + (high - low) * .2F;
}
} // namespace

void Sessions::spawn_egg_call_sound(std::optional<AnimalSpecies> animal, bool young, Vec3 at, DimensionId level,
                                    net::Outbox& out, server::Wire::HostileVoice voice) {
    const auto audience = nearby(at, voice == server::Wire::HostileVoice::ghast ? 80 : 16, level);
    if (audience.empty()) return;
    const auto pitch = voice == server::Wire::HostileVoice::happy_ghast ||
                       voice == server::Wire::HostileVoice::ghastling ? 1.f : animal_pitch(animal_sound_state_, young);
    const auto seed = std::bit_cast<std::int64_t>(sound_random(animal_sound_state_));
    const auto fixed = [](double value) { return static_cast<std::int32_t>(value * 8); };
    out.send(audience, out.share(wire_.spawn_egg_sound(animal, fixed(at.x), fixed(at.y), fixed(at.z), pitch, seed, voice)));
}

server::Wire::HostileVoice Sessions::undead_voice(bool drowned, bool submerged, SkeletonSpecies species,
                                                  bool zombified_piglin) {
    using Voice = server::Wire::HostileVoice;
    if (zombified_piglin) return Voice::zombified_piglin;
    switch (species) {
    case SkeletonSpecies::skeleton: return Voice::skeleton;
    case SkeletonSpecies::stray: return Voice::stray;
    case SkeletonSpecies::bogged: return Voice::bogged;
    case SkeletonSpecies::wither_skeleton: return Voice::wither_skeleton;
    case SkeletonSpecies::none: return submerged ? Voice::submerged : drowned ? Voice::drowned : Voice::zombie;
    }
    throw std::logic_error("invalid undead voice");
}

void Sessions::emit_fish_sound(FishSpecies species, server::Wire::FishSound cue, Vec3 at, DimensionId level,
                               net::Outbox& out, float pitch, std::optional<net::ConnId> except) {
    auto listeners = nearby(at, 16, level);
    if (except) std::erase(listeners, *except);
    if (listeners.empty()) return;
    if (!pitch) pitch = animal_pitch(animal_sound_state_);
    const auto seed = std::bit_cast<std::int64_t>(sound_random(animal_sound_state_));
    out.send(listeners, out.share(wire_.fish_sound(species, cue, static_cast<int>(at.x * 8),
        static_cast<int>(at.y * 8), static_cast<int>(at.z * 8), pitch, seed)));
}

void Sessions::slime_cue(server::Wire::SlimeSound cue, std::uint8_t size, bool magma, Vec3 at,
                         DimensionId level, net::Outbox& out, float pitch) {
    const auto volume = cue == server::Wire::SlimeSound::attack ? 1.f : .4f * size;
    auto audience = nearby(at, 16. * std::max(1.f, volume), level);
    if (audience.empty()) return;
    if (!pitch) pitch = animal_pitch(animal_sound_state_);
    const auto fixed = [](double n) { return static_cast<std::int32_t>(8 * n); };
    out.send(audience, out.share(wire_.slime_sound(cue, size, magma, fixed(at.x), fixed(at.y), fixed(at.z),
                                                  pitch, std::bit_cast<std::int64_t>(sound_random(animal_sound_state_)))));
}

void Sessions::slime_action(const TraceRecord& event, net::Outbox& out) {
    using Action = contracts::slime_sound::Action;
    using Cue = server::Wire::SlimeSound;
    const auto action = static_cast<Action>(event.a >> 8);
    const bool contact = action == Action::attack;
    const bool frozen = contact && event.key.phase == Phase::commands && prefix_ &&
                        prefix_->avatar_roots.contains(event.key.root);
    const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(event.c));
    if (!contracts::slime_sound::valid(event.a) ||
        (!frozen && (event.key.phase != Phase::entities || (!contact && !event.key.root))) ||
        !(pitch >= .60f && pitch <= 1.70f))
        throw std::logic_error("invalid slime cue");
    const auto coord = [](std::uint64_t n) { return std::bit_cast<std::int32_t>(std::uint32_t(n)) / 8.; };
    slime_cue(contact ? Cue::attack : action == Action::land ? Cue::land : Cue::jump,
              static_cast<std::uint8_t>(event.a & 127), event.a & 128,
              {coord(event.b >> 32), coord(event.c >> 32), coord(event.b)}, event.dimension, out, pitch);
}

void Sessions::animal_pain(AnimalSpecies species, bool death, bool young, Vec3 at, DimensionId level,
                           net::Outbox& out, server::Wire::HostileVoice voice) {
    auto audience = nearby(at, voice == server::Wire::HostileVoice::ghast ? 80 : 16, level);
    if (audience.empty()) return;
    const auto x = static_cast<std::int32_t>(at.x * 8);
    const auto y = static_cast<std::int32_t>(at.y * 8);
    const auto z = static_cast<std::int32_t>(at.z * 8);
    const auto pitch = voice == server::Wire::HostileVoice::happy_ghast ||
                       voice == server::Wire::HostileVoice::ghastling ? 1.f : animal_pitch(animal_sound_state_, young);
    const auto seed = std::bit_cast<std::int64_t>(sound_random(animal_sound_state_));
    const auto sound = species == AnimalSpecies{} ? wire_.hostile_hurt_sound(voice, death, x, y, z, pitch, seed)
                                                  : wire_.animal_hurt_sound(species, death, x, y, z, pitch, seed);
    out.send(audience, out.share(sound));
}

void Sessions::direct_hit(const runtime::Engine& engine, std::span<const TraceRecord> group,
                          const EntityView::Shooter& shooter, net::Outbox& out) {
    using Sound = server::Wire::PlayerSound;
    using enum TraceKind;
    const auto& source = group.front();
    auto next = source.key;
    const auto has = [&](std::size_t offset, TraceKind kind) {
        ++next.seq;
        return offset < group.size() && group[offset].kind == kind && group[offset].dimension == source.dimension &&
               group[offset].key == next;
    };
    const bool wind = wind_event::source(source.kind);
    const bool ball = wind || fireball_event::source(source.kind);
    const bool ball_blast = fireball_event::blast(source.kind);
    const bool breath = fireball_event::cloud(source.kind);
    if (wind ? !wind_event::valid(source) : ball && !fireball_event::valid(source))
        throw std::logic_error("invalid projectile owner");
    const bool sting = source.kind == pufferfish_sting;
    const bool slime = source.kind == slime_attack;
    const bool sonic = source.kind == warden_sonic;
    const bool reflected = source.kind == armor_thorns;
    const bool spines = reflected || source.kind == guardian_thorns;
    const bool ray = source.kind == guardian_ray;
    const bool guardian = source.kind == guardian_thorns || ray || source.kind == guardian_attack;
    const bool warden = sonic || source.kind == warden_attack;
    const bool boar = source.kind == hoglin_attack || source.kind == zoglin_attack || source.kind == ravager_attack;
    const bool melee = reflected || source.kind == panda_attack || source.kind == bear_attack || source.kind == fox_attack ||
        source.kind == rabbit_attack || source.kind == goat_attack || source.kind == bee_attack || source.kind == wolf_attack || source.kind == creaking_swing || source.kind == phantom_attack || guardian || boar || source.kind == piglin_attack || source.kind == brute_attack ||
                       source.kind == vindicator_attack || source.kind == vex_attack || source.kind == ravager_wave ||
                       slime || sting || source.kind == endermite_attack || source.kind == hostile_attack ||
                       source.kind == spider_attack || source.kind == silverfish_attack || source.kind == iron_golem_attack ||
                       source.kind == blaze_attack ||
                       warden || source.kind == enderman_attack || source.kind == dragon_attack;
    const bool witch = source.kind == witch_splash_source;
    const bool jaw = source.kind == fang_strike || source.kind == fang_hurt;
    const bool anonymous = source.kind == fang_strike && !source.a;
    const bool splash = breath || witch || jaw || source.kind == player_splash_source;
    const bool crystal = source.kind == crystal_blast_source;
    const bool cart = source.kind == cart_blast_source || source.kind == player_cart_blast_source;
    const bool blast = crystal || cart || creeper_event::mob_blast(source.kind);
    const bool fireworks = source.kind == firework_damage_source;
    const bool drowned = source.kind == drowned_trident_source;
    const bool skeleton = source.kind == skeleton_arrow_source;
    const bool mob_shot = source.kind == fang_strike || witch || drowned || skeleton || (ball && !fireball_event::player(source.kind) && source.kind != player_wind_source);
    const bool trident = drowned || source.kind == trident_damage_source;
    const auto animate = [&](EntityView::Target target) {
        if (reflected || guardian || source.kind == panda_attack || source.kind == bear_attack || source.kind == fox_attack ||
        source.kind == rabbit_attack || source.kind == goat_attack || source.kind == bee_attack || source.kind == wolf_attack || source.kind == creaking_swing || source.kind == phantom_attack || source.kind == ravager_wave) return;
        if (!boar) view_.animal_animation(target, 0, out);
        if (boar || source.kind == iron_golem_attack) {
            std::size_t staged{};
            view_.animal_event(target, out, staged, 4);
        }
    };
    if (melee && !slime && !source.b && !source.c) {
        if (reflected || sting || warden || !source.a || source.key.phase != Phase::entities || source.key.root != source.a)
            throw std::logic_error("inconsistent hostile swing");
        if (source.kind != blaze_attack) animate({source.dimension, {source.a}});
        return;
    }
    if (!melee && group.size() > 1) {
        const auto kind = group[1].kind;
        if (splash ? kind == animal_splash_hurt :
            kind == animal_arrow_hurt || kind == animal_snowball_hit ||
            kind == undead_variant_projectile_hurt ||
            kind == endermite_projectile_hurt || kind == hostile_projectile_hurt ||
            kind == blaze_hurt || kind == ghast_hurt || kind == breeze_hurt || kind == witch_hurt || kind == cat_hurt ||
                kind == villager_hurt || kind == zombie_villager_hurt ||
                contracts::equipped_species(contracts::strike::ground_species(kind)) ||
            kind == warden_projectile_hurt || kind == enderman_projectile_hurt ||
            kind == silverfish_projectile_hurt || kind == iron_golem_projectile_hurt || kind == slime_projectile_hurt ||
            kind == spider_projectile_hurt || kind == fish_projectile_hurt) return;
    }
    if (!has(1, player_hurt)) throw std::logic_error("missing hurt record");
    const auto& injury = group[1];
    const bool blocked = injury.c & hurt_event::blocked;
    const bool fresh = injury.c & hurt_event::fresh;
    const bool killed = injury.c & hurt_event::killed;
    const bool impulse = injury.c & hurt_event::impulse;
    const auto angle = std::bit_cast<float>(static_cast<std::uint32_t>(injury.c >> 32));
    const auto harm = fireball_event::skull(source.kind) ?
                          (source.a || source.b ? gameplay::Harm::wither_skull : gameplay::Harm::magic) :
                      fireball_event::bullet(source.kind) ? gameplay::Harm::mob_projectile :
                      fireball_event::spit(source.kind) ? gameplay::Harm::spit :
                      wind ? gameplay::Harm::wind_charge : breath ? gameplay::Harm::dragon_breath :
                      ball_blast ? (source.a || source.b ? gameplay::Harm::player_explosion : gameplay::Harm::explosion) :
                      ball ? (source.a || source.b ? gameplay::Harm::fireball : gameplay::Harm::unattributed_fireball) :
                      (crystal || cart) && !source.b && !source.c ? gameplay::Harm::explosion :
                      blast ? gameplay::Harm::player_explosion : trident ? gameplay::Harm::trident :
        ray ? gameplay::Harm::guardian_ray : spines ? gameplay::Harm::thorns :
        sonic ? gameplay::Harm::sonic_boom : melee ? gameplay::Harm::mob_attack : fireworks ? gameplay::Harm::fireworks :
        splash ? gameplay::Harm::magic : gameplay::Harm::arrow;
    const auto direct_id = melee || blast ? source.a : source.c;
    if ((injury.c & 255) != std::to_underlying(harm) || !std::isfinite(angle) || !direct_id ||
        (blocked && (fresh || killed || sonic || (((!melee && !blast && !ball_blast) || warden) && impulse))) || (impulse && !has(2, player_impulse)))
        throw std::logic_error("invalid direct injury");
    const auto& level_id = source.dimension;
    const EntityView::Target source_id{level_id, {direct_id}};
    if (source.kind == fang_hurt && !(source.a || source.b)) throw std::logic_error("missing fang owner");
    if ((witch || source.kind == fang_strike) && (source.b || source.a == direct_id))
        throw std::logic_error("invalid potion caster");
    if ((trident || skeleton) && ((mob_shot && source.b) || source.key.phase != Phase::entities ||
                                  source.key.root != direct_id || (impulse && group[2].pos != injury.pos)))
        throw std::logic_error("inconsistent direct projectile injury");
    if (crystal && (!view_.crystal_source(source) || (impulse && group[2].pos != injury.pos)))
        throw std::logic_error("invalid crystal blast recipient");
    if (cart && (!cart_event::victim(source) || (impulse && group[2].pos != injury.pos)))
        throw std::logic_error("inconsistent TNT minecart blast recipient");
    if ((ball || splash || fireworks || (blast && !crystal && !cart)) && ((splash && blocked) || source.key.phase != Phase::entities ||
                                  source.key.root != direct_id || (impulse && group[2].pos != injury.pos)))
        throw std::logic_error("inconsistent area injury");
    if (melee) {
        const bool frozen_sting = (sting || slime) && source.key.phase == Phase::commands && prefix_ &&
                                  prefix_->avatar_roots.contains(source.key.root);
        const bool reflection = spines && source.key.phase == Phase::commands;
        if ((!reflection && !frozen_sting && (source.key.phase != Phase::entities || source.key.root != (sting || slime ? 0 : direct_id))) ||
            (slime ? source.b > 1 || source.c : source.b != injury.a || source.c != injury.b) ||
            (impulse && group[2].pos != injury.pos))
            throw std::logic_error("inconsistent hostile attack");
        if (!sting && !slime && !warden && source.kind != dragon_attack && source.kind != blaze_attack) animate(source_id);
    }
    const auto owner = crystal || source.kind == player_cart_blast_source ? online_.find({source.b, source.c}) :
                       melee || blast || mob_shot ? online_.end() : online_.find({source.a, source.b});
    const auto* actor = owner == online_.end() || players_.at(owner->second).dimension != level_id ?
        nullptr : &players_.at(owner->second);
    const auto recipient = online_.find({injury.a, injury.b});
    if (recipient == online_.end() || players_.at(recipient->second).dimension != level_id) return;
    const auto& victim = players_.at(recipient->second);
    const auto audience = [&](auto send) {
        send(victim.id, victim.number);
        if (const auto seen = followers_.find(victim.id); seen != followers_.end())
            for (const auto viewer : seen->second) send(viewer, clients_.at(viewer).others.at(victim.id));
    };
    const auto sound = [&](Sound kind, bool self) {
        auto listeners = nearby(victim.position, 16, level_id);
        if (!self) std::erase(listeners, victim.id);
        if (listeners.empty()) return;
        const auto pitch = melee || ball || splash || fireworks || trident || blast ? animal_pitch(animal_sound_state_) : 1.f;
        const float volume = kind == Sound::shield_break ? .8f : 1.f;
        out.send(listeners, out.share(wire_.player_sound(kind, victim.position, volume, pitch, static_cast<std::int64_t>(sound_seed_++))));
    };
    auto& view = AvatarView::of(clients_.at(victim.id).avatar);
    if (impulse) {
        const auto& push = group[2];
        view.impulse = Vec3{bits_double(push.a), bits_double(push.b), bits_double(push.c)};
        view.lifted |= (melee || fresh) && view.impulse->y > 0;
        view.hurt_velocity |= fresh;
    }
    if (blocked) {
        if (warden) {
            auto key = view.use && view.use->shield ? ItemCooldown::key(view.use->stack) : std::string("minecraft:shield");
            view.cooldowns.start(victim.id, {std::move(key), 100}, wire_, out);
            view.use.reset();
            view.released = view.data.living = view.data.living.value_or(0) & 2;
        }
        if (bundle_.protocol == 769) {
            audience([&](auto id, int n) {
                if (warden) out.send(id, wire_.entity_event(n, 30));
                out.send(id, wire_.entity_event(n, 29));
            });
        } else if (warden) {
            sound(Sound::shield_break, true);
            const auto& registry = config_.data ? config_.data->registries : *server::synced_registries(bundle_.protocol);
            const auto type = server::registry_index(registry, "minecraft:damage_type", "minecraft:mob_attack").value();
            audience([&](auto id, int n) {
                const auto actor_id = view_.network_id(id, source_id).value_or(-1);
                out.send(id, wire_.damage_event(n, type, actor_id, actor_id));
            });
        } else sound(Sound::shield_block, true);
        sound(Sound::hurt, false);
        return;
    }
    combat_damage(victim, out, melee || blast || actor != nullptr || (mob_shot && source.a));
    if (fresh) {
        const auto& registries = config_.data ? config_.data->registries : *server::synced_registries(bundle_.protocol);
        const auto type = ball ? gameplay::player::damage_type(harm) :
                          harm == gameplay::Harm::explosion ? "minecraft:explosion" :
                          blast ? "minecraft:player_explosion" : trident ? "minecraft:trident" :
            ray ? "minecraft:indirect_magic" : spines ? "minecraft:thorns" :
            sonic ? "minecraft:sonic_boom" : melee ? "minecraft:mob_attack" : fireworks ? "minecraft:fireworks" :
            anonymous ? "minecraft:magic" : splash ? "minecraft:indirect_magic" : "minecraft:arrow";
        const auto index = server::registry_index(registries, "minecraft:damage_type", type).value();
        audience([&](auto id, int n) {
            // Resolve each end independently before the ordered removal.
            const auto direct = anonymous ? -1 : crystal ? view_.crystal_number(id) :
                                cart ? view_.blast_number(id, source_id) : view_.network_id(id, source_id).value_or(-1);
            const auto cause = source.kind == fireball_source && !source.a ? direct :
                mob_shot ? view_.network_id(id, {level_id, {source.a}}).value_or(-1) :
                source.kind == cart_blast_source && source.b ? view_.network_id(id, {level_id, {source.b}}).value_or(-1) :
                melee || (blast && !crystal && !cart) ? direct : actor ? shooter(id, actor->key()).value_or(-1) : -1;
            out.send(id, wire_.damage_event(n, index, cause, direct));
        });
        if (!blast && !ball_blast) out.send(victim.id, wire_.hurt_animation(victim.number, angle));
        if ((!blast && !ball_blast) || !view.protection.contains(injury.key))
            sound(killed ? Sound::death : spines && bundle_.protocol == 769 ? Sound::thorns_hit : Sound::hurt, false);
    }
    if (killed) {
        using gameplay::EntityKind;
        std::optional<protocol::Uuid> uuid;
        const bool known_mob = mob_shot && source.a;
        auto kind = fireball_event::bullet(source.kind) ? EntityKind::shulker_bullet :
            fireball_event::skull(source.kind) || fireball_event::skull_blast(source.kind) ? EntityKind::wither_skull :
            fireball_event::spit(source.kind) ? EntityKind::llama_spit :
            wind ? EntityKind::wind_charge : breath ? EntityKind::area_effect_cloud : ball ? EntityKind::fireball :
            cart ? EntityKind::minecart : crystal ? EntityKind::end_crystal :
            source.kind == wither_blast_source ? EntityKind::wither : blast ? EntityKind::creeper :
            jaw ? (known_mob ? EntityKind::evoker : EntityKind::evoker_fangs) :
            witch && known_mob ? EntityKind::witch :
            skeleton ? EntityKind::arrow : known_mob ? EntityKind::drowned : trident ? EntityKind::trident :
            splash ? EntityKind::splash : fireworks ? EntityKind::firework_rocket :
            slime ? (source.b ? EntityKind::magma_cube : EntityKind::slime) :
            source.kind == goat_attack ? EntityKind::goat :
            source.kind == panda_attack ? EntityKind::panda :
            source.kind == bear_attack ? EntityKind::polar_bear :
            source.kind == rabbit_attack ? EntityKind::rabbit :
            source.kind == fox_attack ? EntityKind::fox :
            source.kind == bee_attack ? EntityKind::bee :
            source.kind == wolf_attack ? EntityKind::wolf :
            source.kind == creaking_swing ? EntityKind::creaking :
            source.kind == phantom_attack ? EntityKind::phantom :
            guardian ? EntityKind::guardian : warden ? EntityKind::warden :
            source.kind == dragon_attack ? EntityKind::ender_dragon :
            source.kind == hoglin_attack ? EntityKind::hoglin :
            source.kind == zoglin_attack ? EntityKind::zoglin :
            source.kind == piglin_attack ? EntityKind::piglin :
            source.kind == brute_attack ? EntityKind::piglin_brute :
            (source.kind == ravager_attack || source.kind == ravager_wave) ? EntityKind::ravager :
            source.kind == vindicator_attack ? EntityKind::vindicator :
            source.kind == vex_attack ? EntityKind::vex :
            source.kind == blaze_attack ? EntityKind::blaze :
            source.kind == enderman_attack ? EntityKind::enderman :
            source.kind == silverfish_attack ? EntityKind::silverfish :
            source.kind == iron_golem_attack ? EntityKind::iron_golem :
            source.kind == spider_attack ? EntityKind::spider :
            sting ? EntityKind::pufferfish : source.kind == hostile_attack ? EntityKind::zombie : EntityKind::endermite;
        if (cart) {
            if (source.kind == cart_blast_source && source.b) {
                auto cause = engine.entity(level_id, {source.b});
                if (!cause) cause = engine.appearance(level_id, {source.b});
                // A burning arrow can be consumed in this same turn.
                kind = cause ? cause->kind : EntityKind::arrow;
                if (cause && cause->uuid != entity::Uuid{}) uuid = protocol::Uuid{cause->uuid.high, cause->uuid.low};
            }
        } else if (source.kind == creeper_blast_source) {
            const auto id = view_.creeper_identity(victim.id, source_id);
            if (id != entity::Uuid{}) uuid = protocol::Uuid{id.high, id.low};
        } else if (melee || skeleton || source.kind == wither_blast_source || ((ball || splash || fireworks || trident) && !actor)) {
            const auto id = known_mob ? EntityId{source.a} : source_id.second;
            auto body = engine.entity(level_id, id);
            if (!body) body = engine.appearance(level_id, id);
            if (body && (ball || (jaw && known_mob) || (splash && body->kind == EntityKind::area_effect_cloud && body->area_cloud().lingering()) ||
                         (reflected && (body->undead_family() || gameplay::equipped_kind(body->kind))) ||
                         (guardian && body->kind == EntityKind::elder_guardian) ||
                         (source.kind == hostile_attack && body->undead_family()) ||
                         (source.kind == spider_attack && body->spider_family()) ||
                         (skeleton && known_mob && gameplay::arrow_shooter(*body))))
                kind = body->kind;
            if (body && body->kind == kind && body->uuid != entity::Uuid{})
                uuid = protocol::Uuid{body->uuid.high, body->uuid.low};
        }
        avatar_death(victim, harm, false, actor, out, uuid, kind, jaw && !anonymous);
    }
    if (melee || ball || splash || fireworks || trident || blast) {
        view.other_hit = true;
        return;
    }
    if (actor && actor->id != victim.id) out.send(actor->id, wire_.game_event(6, 0));
    if (source.kind == piercing_arrow_source) {
        view.other_hit = true;
        return;
    }
    auto& count = view.data.arrows;
    if (!count) count = 1;
    else if (*count < std::numeric_limits<std::int32_t>::max()) ++*count;
    view.arrow_hit = true;
}

void Sessions::embedded(Player& player, net::Outbox& out) {
    auto& client = clients_.at(player.id);
    auto& view = *client.avatar;
    auto& count = view.data.arrows;
    server::Wire::PlayerData metadata{};
    std::vector<gameplay::attributes::Instance> attributes;
    if (view.pending_hit()) {
        const bool embedded_arrow = std::exchange(view.arrow_hit, false);
        view.other_hit = false;
        const auto& live = *view.previous;
        const auto& life = live.living;
        // Direct sources publish health between the observed
        // velocity updates. Only an arrow changes the embedded count.
        if (view.data.health != life.health) metadata.health = view.data.health = life.health;
        if (view.data.absorption != life.absorption) metadata.absorption = view.data.absorption = life.absorption;
        const auto flags = view.data.flags.value_or(0);
        auto updated = static_cast<std::uint8_t>((flags & ~1) | (life.fire_ticks > 0 ? 1 : 0));
        if (view.splash_shown.any()) {
            // Finish the audience update once, after every grant, wound
            // and projectile retirement. Leave unrelated modifiers queued.
            std::vector<gameplay::effects::Particle> particles;
            bool ambient = !life.effects.empty();
            for (const auto& effect : life.effects) {
                updated |= gameplay::effects::shared_flag(effect.id);
                if (!effect.levels.front().particles) continue;
                particles.push_back(gameplay::effects::particle(effect.id));
                ambient &= effect.levels.front().ambient;
            }
            if (view.data.ambient != ambient) metadata.ambient = view.data.ambient = ambient;
            if (!particles.empty() || view.data.particles != particles)
                metadata.particles = view.data.particles = std::move(particles);
            view.repeat_particles = false;
            std::erase_if(view.next_attributes, [&](const auto& attribute) {
                for (std::uint8_t id = 0; id < gameplay::effects::count; ++id) {
                    if (!view.splash_shown.test(id)) continue;
                    const auto change = gameplay::attributes::effect_modifier(id, 0);
                    if (change && change->attribute == attribute.attribute) {
                        attributes.push_back(attribute);
                        return true;
                    }
                }
                return false;
            });
            view.splash_shown.reset();
        }
        if (flags != updated) metadata.flags = view.data.flags = updated;
        view.burning = life.fire_ticks > 0;
        if (!client.health || std::get<0>(*client.health) != life.health || std::get<1>(*client.health) != live.food ||
            (std::get<2>(*client.health) == 0) != (live.saturation == 0)) {
            client.health.emplace(life.health, live.food, live.saturation);
            out.send(player.id, wire_.set_health(life.health, live.food, live.saturation));
        }
        view.hold_health = false;
        if (embedded_arrow) metadata.arrows = count;
        else if (!metadata.health && !metadata.absorption && !metadata.flags && !metadata.particles &&
                 !metadata.ambient && attributes.empty()) return;
    } else {
        // Removing one of several arrows starts the next interval. Further
        // hits do not restart an active interval. A new body has no arrows.
        if (!count || !view.arrow_delay || --view.arrow_delay) return;
        metadata.arrows = --*count;
        if (!*count) count.reset();
        else view.arrow_delay = AvatarView::arrow_lifetime(*count);
    }
    const auto publish = [&](net::ConnId id, int number) {
        if (metadata.arrows || metadata.health || metadata.absorption || metadata.flags || metadata.particles || metadata.ambient)
            out.send(id, wire_.player_data(number, metadata));
        if (!attributes.empty()) out.send(id, wire_.update_attributes(number, attributes));
    };
    publish(player.id, player.number);
    if (const auto seen = followers_.find(player.id); seen != followers_.end())
        for (const auto id : seen->second) publish(id, clients_.at(id).others.at(player.id));
}

} // namespace circuit::view
