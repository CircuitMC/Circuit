// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar.hpp"
#include <circuit/contracts/animal_health.hpp>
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
                            std::optional<Vec3> melee_velocity, bool thrown) {
    if (!portal_view_) return;
    const bool melee = direct && direct->kind == TraceKind::player_attack;
    if (direct && direct->kind == TraceKind::player_arrow_source && !thrown) {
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
        const auto cause = direct && shooter ? shooter(peer, {direct->a, direct->b}).value_or(-1) : -1;
        const auto source = melee ? cause : direct ? network_id(peer, {target.first, {direct->c}}).value_or(-1) : -1;
        out.send(peer, wire_.damage_event(*id, type, cause, source));
        if (++staged == 4096) {
            out.flush();
            staged = 0;
        }
    }
}

void Sessions::animal_arrow_feedback(std::span<const TraceRecord> group, const EntityView::Shooter& shooter,
                                      net::Outbox& out, std::size_t& staged) {
    using enum TraceKind;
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
    const bool mite = species == AnimalSpecies{};
    if (key.phase != Phase::entities || !location.a || (mite ? young : species < AnimalSpecies::chicken) ||
        species > AnimalSpecies::pig || group.size() < 2 || !adjacent(group[1]) ||
        !animal_arrow_event::valid_source(group[1].kind, flags))
        throw std::logic_error("invalid animal injury origin");
    const bool splash = group[1].kind == player_splash_source;
    const auto* direct = splash || group[1].kind == player_arrow_source ? &group[1] : nullptr;
    if (direct && (direct->c != key.root || !direct->c || group.size() < 3 || !adjacent(group[2]) ||
                   (splash ? group[2].kind != animal_splash_hurt :
                    mite ? group[2].kind != endermite_projectile_hurt :
                           group[2].kind != animal_arrow_hurt && group[2].kind != animal_snowball_hit)))
        throw std::logic_error("invalid animal projectile source");
    // A resisted arrow and a thrown egg can both leave health
    // unchanged. Only the thrown contact has a separate impact tail.
    const bool resisted = flags & animal_arrow_event::resisted;
    const bool thrown = direct && !splash &&
        (mite ? !resisted && group[2].b == group[2].c : group[2].kind == animal_snowball_hit);
    if (thrown) {
        if (resisted || guarded || death || group.size() < 4 || !adjacent(group[3]))
            throw std::logic_error("invalid projectile contact");
        const auto tail = group.subspan(3);
        const auto& hit = tail.front().kind == egg_hatched ? tail[hatch_impact(tail, bundle_.protocol)] : tail.front();
        // Pearl impacts carry the owner's UUID instead of a target category.
        const bool linked = hit.kind == pearl_hit ? hit.b == direct->a && hit.c == direct->b :
            (hit.kind == snowball_hit || hit.kind == egg_hit) && std::uint32_t(hit.c) == 1;
        if (!linked || hit.a != key.root) throw std::logic_error("unlinked projectile contact");
    }
    const auto& wound = group[direct ? 2 : 1];
    const auto before = read_animal_health(wound.c);
    const auto after = read_animal_health(wound.b);
    if (wound.a != location.a || wound.pos != location.pos || (!direct && key.root != wound.a) ||
        !before || !after || !*before || (thrown || resisted ? *after != *before : *after >= *before) ||
        death != (*after == 0))
        throw std::logic_error("invalid arrow wound");
    const auto name = splash ? "minecraft:indirect_magic" : thrown ? "minecraft:thrown" : direct ? "minecraft:arrow" :
        wound.kind == animal_lava_hurt ? "minecraft:lava" :
        wound.kind == animal_arrow_burn ? "minecraft:on_fire" :
        flags & animal_arrow_event::wither ? "minecraft:wither" : "minecraft:magic";
    const auto& registry = config_.data ? config_.data->registries : *server::synced_registries(bundle_.protocol);
    const auto type = server::registry_index(registry, "minecraft:damage_type", name);
    if (!type) throw std::logic_error("missing animal damage type");
    view_.animal_hit({location.dimension, {wound.a}}, direct, key.tick, guarded, *type, shooter, out, staged, {}, thrown);
    if (guarded) return;

    const auto coord = [](std::uint64_t word) { return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(word)); };
    const auto x = coord(location.b >> 32), y = coord(location.c >> 32), z = coord(location.b);
    animal_pain(species, death, young, {x / 8., y / 8., z / 8.}, location.dimension, out);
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

void Sessions::spawn_egg_call_sound(std::optional<AnimalSpecies> animal, Vec3 at, DimensionId level, net::Outbox& out) {
    const auto audience = nearby(at, 16, level);
    if (audience.empty()) return;
    const auto pitch = animal_pitch(animal_sound_state_);
    const auto seed = std::bit_cast<std::int64_t>(sound_random(animal_sound_state_));
    const auto fixed = [](double value) { return static_cast<std::int32_t>(value * 8); };
    out.send(audience, out.share(wire_.spawn_egg_sound(animal, fixed(at.x), fixed(at.y), fixed(at.z), pitch, seed)));
}

void Sessions::animal_pain(AnimalSpecies species, bool death, bool young, Vec3 at, DimensionId level, net::Outbox& out) {
    auto audience = nearby(at, 16, level);
    if (audience.empty()) return;
    const auto x = static_cast<std::int32_t>(at.x * 8);
    const auto y = static_cast<std::int32_t>(at.y * 8);
    const auto z = static_cast<std::int32_t>(at.z * 8);
    const auto pitch = animal_pitch(animal_sound_state_, young);
    const auto seed = std::bit_cast<std::int64_t>(sound_random(animal_sound_state_));
    // Only a validated endermite strike has no livestock species.
    const auto sound = species == AnimalSpecies{} ? wire_.endermite_hurt_sound(death, x, y, z, pitch, seed)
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
    const bool mite = source.kind == endermite_attack;
    const bool splash = source.kind == player_splash_source;
    if (mite && !source.b && !source.c) {
        if (!source.a || source.key.phase != Phase::entities || source.key.root != source.a)
            throw std::logic_error("inconsistent endermite swing");
        view_.animal_animation({source.dimension, {source.a}}, 0, out);
        return;
    }
    if (!mite && group.size() > 1) {
        const auto kind = group[1].kind;
        if (splash ? kind == animal_splash_hurt :
            kind == animal_arrow_hurt || kind == animal_snowball_hit || kind == endermite_projectile_hurt) return;
    }
    if (!has(1, player_hurt)) throw std::logic_error("missing hurt record");
    const auto& injury = group[1];
    const bool blocked = injury.c & hurt_event::blocked;
    const bool fresh = injury.c & hurt_event::fresh;
    const bool killed = injury.c & hurt_event::killed;
    const bool impulse = injury.c & hurt_event::impulse;
    const auto angle = std::bit_cast<float>(static_cast<std::uint32_t>(injury.c >> 32));
    const auto harm = mite ? gameplay::Harm::mob_attack : splash ? gameplay::Harm::magic : gameplay::Harm::arrow;
    const auto direct_id = mite ? source.a : source.c;
    if ((injury.c & 255) != std::to_underlying(harm) || !std::isfinite(angle) || !direct_id ||
        (blocked && (fresh || killed || (!mite && impulse))) || (impulse && !has(2, player_impulse)))
        throw std::logic_error("invalid direct injury");
    const auto& level_id = source.dimension;
    const EntityView::Target source_id{level_id, {direct_id}};
    if (splash && (blocked || source.key.phase != Phase::entities || source.key.root != direct_id))
        throw std::logic_error("inconsistent splash injury");
    if (mite) {
        if (source.key.phase != Phase::entities || source.key.root != direct_id ||
            source.b != injury.a || source.c != injury.b || (impulse && group[2].pos != injury.pos))
            throw std::logic_error("inconsistent endermite attack");
        view_.animal_animation(source_id, 0, out);
    }
    const auto owner = mite ? online_.end() : online_.find({source.a, source.b});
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
        const auto pitch = mite || splash ? animal_pitch(animal_sound_state_) : 1.f;
        out.send(listeners, out.share(wire_.player_sound(kind, victim.position, 1, pitch, static_cast<std::int64_t>(sound_seed_++))));
    };
    auto& view = AvatarView::of(clients_.at(victim.id).avatar);
    if (impulse) {
        const auto& push = group[2];
        view.impulse = Vec3{bits_double(push.a), bits_double(push.b), bits_double(push.c)};
        view.lifted |= (mite || fresh) && view.impulse->y > 0;
        view.hurt_velocity |= fresh;
    }
    if (blocked) {
        if (bundle_.protocol == 769)
            audience([&](auto id, int n) { out.send(id, wire_.entity_event(n, 29)); });
        else sound(Sound::shield_block, true);
        sound(Sound::hurt, false);
        return;
    }
    combat_damage(victim, out, mite || actor != nullptr);
    if (fresh) {
        const auto& registries = config_.data ? config_.data->registries : *server::synced_registries(bundle_.protocol);
        const auto type = mite ? "minecraft:mob_attack" : splash ? "minecraft:indirect_magic" : "minecraft:arrow";
        const auto index = server::registry_index(registries, "minecraft:damage_type", type).value();
        audience([&](auto id, int n) {
            // Resolve each end independently before the ordered removal.
            const auto direct = view_.network_id(id, source_id).value_or(-1);
            const auto cause = mite ? direct : actor ? shooter(id, actor->key()).value_or(-1) : -1;
            out.send(id, wire_.damage_event(n, index, cause, direct));
        });
        out.send(victim.id, wire_.hurt_animation(victim.number, angle));
        sound(killed ? Sound::death : Sound::hurt, false);
    }
    if (killed) {
        std::optional<protocol::Uuid> uuid;
        if (mite || (splash && !actor)) {
            auto body = engine.entity(level_id, source_id.second);
            if (!body) body = engine.appearance(level_id, source_id.second);
            const auto kind = mite ? gameplay::EntityKind::endermite : gameplay::EntityKind::splash;
            if (body && body->kind == kind && body->uuid != entity::Uuid{})
                uuid = protocol::Uuid{body->uuid.high, body->uuid.low};
        }
        avatar_death(victim, harm, false, actor, out, uuid, splash);
    }
    if (mite || splash) {
        view.other_hit = true;
        return;
    }
    if (actor && actor->id != victim.id) out.send(actor->id, wire_.game_event(6, 0));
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
