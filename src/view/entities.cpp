// SPDX-License-Identifier: AGPL-3.0-only
#include "entities.hpp"
#include "throwable.hpp"
#include "give_feedback.hpp"
#include "avatar.hpp"
#include "../server/arrow_effects.hpp"
#include <utility>
#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace circuit::view {
using namespace contracts;
using gameplay::Entity;
using gameplay::EntityKind;
using net::ConnId;

namespace {
ChunkKey center(EntityView::Camera camera) {
    if (!within_border(camera.position)) throw std::invalid_argument("camera outside the world");
    return {camera.dimension, chunk_of(block_of({camera.position.x, 0, camera.position.z}))};
}

protocol::Uuid display_uuid(const Entity& e) {
    if (e.uuid != entity::Uuid{}) return {e.uuid.high, e.uuid.low};
    // Unmigrated worlds have no persistent UUID. Keep the first server's
    // wire-only fallback and never write it back into the simulation.
    return {0x43697263756974ULL, e.id.value};
}

struct AnimalDefaults {
    float health, speed;
};

// Stationary animals have no custom health or equipment.
// Both servers widen the single-precision base speed for the attribute.
AnimalDefaults animal_defaults(AnimalSpecies species) {
    switch (species) {
    case AnimalSpecies::chicken: return {4, 0.25F};
    case AnimalSpecies::cow: return {10, 0.2F};
    case AnimalSpecies::sheep: return {8, 0.23F};
    case AnimalSpecies::pig: return {10, 0.25F};
    }
    throw std::logic_error("unknown animal species");
}

protocol::Writer packet(const server::Wire& wire, std::string_view name) {
    protocol::Writer writer;
    writer.varint(wire.ids().id(protocol::State::play, protocol::Bound::clientbound, name));
    return writer;
}

protocol::Bytes animal_metadata(const server::Wire& wire, std::int32_t id, const gameplay::AnimalPayload& state,
                                float health, bool initial, bool age_changed, bool hurt, std::optional<std::uint8_t> coat,
                                const server::Wire::PlayerData* changes = nullptr, std::optional<AnimalSpecies> species = {}) {
    auto w = packet(wire, "set_entity_data");
    w.varint(id);
    const bool baby = state.timers.age < 0;
    if (changes && changes->flags) w.u8(0).varint(0).u8(*changes->flags);
    if (initial && state.no_gravity) w.u8(5).varint(8).boolean(true);
    if (initial || hurt) {
        if (health == 0) w.u8(6).varint(21).varint(7); // dying
        w.u8(9).varint(3).f32(health);
    }
    if (changes) {
        if (changes->particles) wire.write_particles(w, *changes->particles);
        if (changes->ambient) w.u8(11).varint(8).boolean(*changes->ambient);
        if (changes->arrows) w.u8(12).varint(1).varint(*changes->arrows);
    }
    if (initial && state.timers.no_ai) w.u8(15).varint(0).u8(1);
    // Damage alone does not change the age flag.
    if (initial ? baby : age_changed) w.u8(16).varint(8).boolean(baby);
    // White is the default color. Both releases use bit four for a shorn sheep.
    if (coat) w.u8(17).varint(0).u8(*coat);
    if (initial && species && wire.protocol() == 772 && state.variant != AnimalVariant::temperate) {
        // All three registries order cold, temperate, warm. Their tracked
        // data serializers and the pig's field index are distinct.
        const int variant = state.variant == AnimalVariant::cold ? 0 : 2;
        switch (*species) {
        case AnimalSpecies::cow: w.u8(17).varint(23).varint(variant); break;
        case AnimalSpecies::chicken: w.u8(17).varint(28).varint(variant); break;
        case AnimalSpecies::pig: w.u8(18).varint(27).varint(variant); break;
        case AnimalSpecies::sheep: throw std::logic_error("unexpected sheep variant");
        }
    }
    return w.u8(0xff).take();
}

using Motion = gameplay::AnimalMotionEffects;
bool speed_changed(Motion a, Motion b) {
    return a.speed != b.speed || a.slowness != b.slowness;
}

protocol::Bytes animal_speed(const server::Wire& wire, std::int32_t id, float base, Motion now = {},
                             std::optional<Motion> previous = {}) {
    // The same registry IDs as the player attributes, but a species or
    // command-specific base. Reset an expired attribute with zero modifiers.
    const bool speed = !previous || speed_changed(now, *previous);
    const bool safe = previous ? now.jump_boost != previous->jump_boost : now.jump_boost != 0;
    const bool later = wire.ids().protocol() >= 772;
    auto w = packet(wire, "update_attributes");
    w.varint(id).varint(speed + safe);
    const auto write = [&](std::optional<gameplay::attributes::Modifier> m) {
        if (m) w.string(std::string("minecraft:").append(m->id)).f64(m->amount).u8(static_cast<std::uint8_t>(m->operation));
    };
    if (speed) {
        w.varint(later ? 22 : 21).f64(base).varint((now.speed != 0) + (now.slowness != 0));
        write(now.speed_modifier());
        write(now.slowness_modifier());
    }
    if (safe) {
        w.varint(later ? 24 : 23).f64(3.).varint(now.jump_boost != 0);
        write(now.jump_modifier());
    }
    return w.take();
}

protocol::Bytes vertical_move(const server::Wire& wire, std::int32_t id, std::int16_t dy, bool grounded) {
    return packet(wire, "move_entity_pos").varint(id).i16(0).i16(dy).i16(0).boolean(grounded).take();
}

// Body and head carry independent packed angles. A watched mate can
// guide the head before the first path step. Rebuild from elapsed time
// on a new subscription without asking the engine about hidden peers.
float look_at_mate(const gameplay::animal::CowActivity& activity, Vec3 feet,
                   const Vec3* mate, std::optional<float> previous) {
    if (!mate) return previous.value_or(activity.yaw);
    const auto dx = mate->x - feet.x, dz = mate->z - feet.z;
    if (dx == 0 && dz == 0) return previous.value_or(activity.yaw);
    const auto turn = [](float from, float to, float limit) {
        auto delta = std::fmod(to - from, 360.f);
        if (delta < -180) delta += 360;
        if (delta >= 180) delta -= 360;
        return from + std::clamp(delta, -limit, limit);
    };
    const auto desired = static_cast<float>(std::atan2(dz, dx) * (180.f / std::numbers::pi_v<float>)) - 90.f;
    auto head = turn(previous.value_or(0.f), desired, previous ? 10.f : 10.f * (activity.elapsed + 1));
    if (activity.waypoint_code) head = turn(activity.yaw, head, 75.f);
    return head;
}

std::uint8_t packed_angle(float yaw) {
    return static_cast<std::uint8_t>(static_cast<int>(std::floor(static_cast<double>(yaw) * 256. / 360.)));
}

bool changed_speed(Vec3 current, Vec3 last) {
    const auto x = current.x - last.x, y = current.y - last.y, z = current.z - last.z;
    // The largest observed silent delta was 0.00031594 blocks/tick,
    // and the smallest observed update was 0.00031728.
    return x * x + y * y + z * z > 1.e-7 || (current == Vec3{} && last != Vec3{});
}

protocol::Bytes walk_update(const server::Wire& wire, std::int32_t id, const Entity& e,
                            Vec3 old, float old_yaw, bool was_grounded, float old_pitch = 0.f) {
    const auto yaw = e.kind == EntityKind::endermite ? e.endermite().yaw : e.animal().activity.yaw;
    const auto pitch = e.kind == EntityKind::endermite ? e.endermite().pitch : 0.f;
    const auto unit = [](double x) { return std::floor(x * 4096 + 0.5); };
    const auto dx = unit(e.position.x) - unit(old.x), dy = unit(e.position.y) - unit(old.y);
    const auto dz = unit(e.position.z) - unit(old.z);
    const auto fits = [](double d) { return d >= INT16_MIN && d <= INT16_MAX; };
    if (e.on_ground != was_grounded || !fits(dx) || !fits(dy) || !fits(dz)) {
        return packet(wire, "entity_position_sync").varint(id)
            .f64(e.position.x).f64(e.position.y).f64(e.position.z)
            .f64(e.velocity.x).f64(e.velocity.y).f64(e.velocity.z)
            .f32(yaw).f32(pitch).boolean(e.on_ground).take();
    }
    const bool moved = dx != 0 || dy != 0 || dz != 0;
    const bool turned = packed_angle(yaw) != packed_angle(old_yaw) || packed_angle(pitch) != packed_angle(old_pitch);
    if (!moved && !turned) return {};
    auto w = packet(wire, !moved ? "move_entity_rot" : turned ? "move_entity_pos_rot" : "move_entity_pos");
    w.varint(id);
    if (moved) w.i16(static_cast<std::int16_t>(dx)).i16(static_cast<std::int16_t>(dy)).i16(static_cast<std::int16_t>(dz));
    if (turned) w.angle(yaw).angle(pitch);
    return w.boolean(e.on_ground).take();
}
} // namespace

EntityView::EntityView(const VersionBundle& bundle, std::int32_t first_entity, std::size_t soft_limit,
                       const std::vector<server::RegistryEntries>* standard, ChunkProjection projection,
                       std::string_view flat_biome, bool void_preset, gameplay::BiomeField::Handle biomes, bool stored_biomes)
    : chunks_(bundle, soft_limit, standard, projection, flat_biome, void_preset, std::move(biomes), stored_biomes), wire_(bundle.protocol),
      tables_(*protocol::ContentTables::for_protocol(bundle.protocol)),
      mapping_(*evidence::ContentMapping::for_game_version(bundle.schema.content_release)),
      first_(static_cast<std::uint32_t>(first_entity)),
      item_tracking_limits_(bundle.rules && has_player_rules(bundle.rules->id) && projection == ChunkProjection::current),
      portal_view_(item_tracking_limits_ && bundle.rules->id == portal_rules) {
    if (first_entity < 2) throw std::invalid_argument("reserve a network ID for the player");
}

bool EntityView::in_range(const Camera& camera, const Entity& e) const {
    const auto dx = e.position.x - camera.position.x, dz = e.position.z - camera.position.z;
    double limit = camera.tracking_distance;
    const bool bottle = portal_view_ && (e.kind == EntityKind::experience_bottle || e.kind == EntityKind::splash);
    if (e.kind == EntityKind::splash && !portal_view_) return false;
    const bool mite = e.kind == EntityKind::endermite;
    if (mite && !portal_view_) return false;
    if (bottle || mite || (item_tracking_limits_ && e.kind == EntityKind::item)) {
        // Tracking uses the horizontal distance, including the boundary.
        // A sent column can extend beyond the effective view distance.
        limit = std::min(limit, bottle ? 64.0 : mite ? 128.0 : 96.0);
        if (camera.view_distance >= 2) limit = std::min(limit, 16.0 * camera.view_distance);
    }
    return dx * dx + dz * dz <= limit * limit;
}

std::int32_t EntityView::allocate_shared() {
    if (!shared_last_ && !observers_.empty()) throw std::logic_error("cannot change an active network ID sequence");
    if (shared_last_ >= INT32_MAX) throw std::overflow_error("shared network IDs exhausted");
    return static_cast<std::int32_t>(++shared_last_);
}

bool EntityView::join(std::shared_ptr<net::Peer> peer, Camera camera, net::Outbox* initial, net::RegistryLayout layout) {
    if (!chunks_.join(peer, center(camera), camera.view_distance, initial, layout)) return false;
    const auto id = peer->id();
    const auto it = observers_.find(slot(id));
    if (it != observers_.end()) clear(it->second);
    observers_.insert_or_assign(slot(id), Observer{id, camera, first_});
    return true;
}

void EntityView::unsubscribe(ConnId id, Target target) {
    const auto it = subscribers_.find(target);
    it->second.erase(id);
    if (it->second.empty()) {
        forget_projectile(target);
        subscribers_.erase(it);
    }
}

void EntityView::clear(Observer& observer) {
    for (const auto& [id, _] : observer.candidates) unsubscribe(observer.id, {observer.camera.dimension, id});
    observer.candidates.clear();
    observer.visible.clear();
}

void EntityView::leave(ConnId id) {
    const auto it = observers_.find(slot(id));
    if (it == observers_.end() || it->second.id != id) return;
    chunks_.leave(id);
    clear(it->second);
    observers_.erase(it);
}

void EntityView::move(ConnId id, Camera camera) {
    const auto it = observers_.find(slot(id));
    if (it == observers_.end() || it->second.id != id) return;
    auto& observer = it->second;
    if (camera == observer.camera && !observer.held_item_distance) return;
    chunks_.move(id, center(camera), camera.view_distance);
    // Respawn discards the client-side world but keeps the connection.
    if (camera.dimension != observer.camera.dimension) clear(observer);
    // A preference change alone keeps existing items in their current
    // tracking state. Never mask a movement already queued for this tick.
    const auto& old = observer.camera;
    const bool preference = item_tracking_limits_ && (!observer.moved || observer.held_item_distance) &&
        old.position == camera.position && old.dimension == camera.dimension &&
        old.tracking_distance == camera.tracking_distance && old.view_distance != camera.view_distance &&
        old.view_distance >= 2 && camera.view_distance >= 2;
    if (!preference) observer.held_item_distance = 0;
    else if (!observer.held_item_distance) observer.held_item_distance = old.view_distance;
    observer.camera = camera;
    observer.moved = true;
}

std::optional<EntityView::Target> EntityView::resolve(ConnId id, std::int32_t number) const {
    const auto it = observers_.find(slot(id));
    if (it == observers_.end() || it->second.id != id) return std::nullopt;
    const auto& observer = it->second;
    const auto visible = observer.visible.find(number);
    if (visible == observer.visible.end()) return std::nullopt;
    return Target{observer.camera.dimension, visible->second};
}

std::optional<std::int32_t> EntityView::network_id(ConnId id, Target target) const {
    const auto it = observers_.find(slot(id));
    if (it == observers_.end() || it->second.id != id || it->second.camera.dimension != target.first) return std::nullopt;
    const auto& candidates = it->second.candidates;
    const auto entry = candidates.find(target.second);
    if (entry == candidates.end() || !entry->second.visible) return std::nullopt;
    return entry->second.number;
}

std::int32_t EntityView::number_for(Observer& observer, Target target) {
    if (shared_last_) {
        auto [it, added] = shared_numbers_.try_emplace(target);
        if (added) it->second = allocate_shared();
        return it->second;
    }
    if (observer.next > INT32_MAX) throw std::overflow_error("entity network IDs exhausted");
    return static_cast<std::int32_t>(observer.next++);
}

void EntityView::finish_births(std::vector<BirthUpdate>& updates, net::Outbox& out) {
    for (auto& entry : updates) {
        if (network_id(entry.viewer, entry.target) != entry.number) continue;
        if (entry.hatch) {
            auto& chick = observers_.at(slot(entry.viewer)).candidates.at(entry.target.second);
            if (chick.wound && chick.wound->thrown) {
                chick.wound->hatch_repeat = std::make_unique<protocol::Bytes>(std::move(entry.metadata));
                continue;
            }
        }
        out.send(entry.viewer, vertical_move(wire_, entry.number, 0, entry.grounded));
        if (!entry.metadata.empty()) out.send(entry.viewer, entry.metadata);
    }
}

void EntityView::forget_projectile(Target target) {
    if (!throws_.empty()) throws_.erase(target);
    const auto it = arrow_starts_.find(target);
    if (it == arrow_starts_.end()) return;
    arrow_updates_[it->second % arrow_interval].erase(target);
    arrow_starts_.erase(it);
}

void EntityView::display_throw(Observer& observer, Candidate& c, const Entity& e, const gameplay::SnowballThrow& shot,
                               net::Outbox& out, bool born, std::vector<BirthUpdate>* pending, const Shooter& shooter) {
    const Target target{observer.camera.dimension, e.id};
    auto [it, fresh] = throws_.try_emplace(target);
    auto& tracked = it->second;
    tracked = {e.position, e.velocity, shot.yaw, shot.pitch, e.on_ground, fresh ? publication_ : tracked.start};
    if (c.visible) return;
    const auto viewer = observer.id;
    if (!c.number) c.number = number_for(observer, target);
    const auto owner = shooter ? shooter(viewer, shot.owner) : std::nullopt;
    const auto plain = gameplay::entity_kind_name(e.kind);
    // The original potion projectile was split into two types in 1.21.8.
    const auto type = tables_.entity_type(e.kind == EntityKind::splash && wire_.protocol() == 769 ?
                                          "minecraft:potion" : plain).value();
    const auto item = tables_.item_id(shot.projectile.empty() ? plain : mapping_.item_name(shot.projectile.item)).value();
    auto data = wire_.item_metadata(c.number, {item, 1, 0, shot.projectile.components});
    const auto delimiter = packet(wire_, "bundle_delimiter").take();
    out.send(viewer, delimiter);
    out.send(viewer, wire_.spawn_entity(c.number, display_uuid(e), type, e.position, shot.pitch, shot.yaw,
                                          0, owner.value_or(0), e.velocity));
    out.send(viewer, data);
    if (wire_.protocol() == 769) out.send(viewer, wire_.entity_motion(c.number, e.velocity));
    out.send(viewer, delimiter);
    c.flight = std::make_unique<Flight>(e.velocity, shot.yaw, shot.pitch);
    c.position = e.position;
    c.grounded = e.on_ground;
    observer.visible.emplace(c.number, e.id);
    c.visible = true;
    if (!born) return;
    if (pending) pending->push_back({target, viewer, c.number, c.grounded, std::move(data)});
    else {
        out.send(viewer, vertical_move(wire_, c.number, 0, c.grounded));
        out.send(viewer, data);
    }
}

void EntityView::move_throws(net::Outbox& out) {
    // Tracking precedes the next simulation turn. A hit later in that
    // turn still has a live network identity for the final update.
    for (const auto& [target, ball] : throws_) {
        if ((publication_ - ball.start) % 2) continue;
        for (const auto peer : subscribers_.at(target)) {
            const auto number = network_id(peer, target);
            if (!number) continue;
            auto& c = observers_.at(slot(peer)).candidates.at(target.second);
            auto& sent = *c.flight;
            if (changed_speed(ball.velocity, sent.velocity)) {
                out.send(peer, wire_.entity_motion(*number, ball.velocity));
                sent.velocity = ball.velocity;
            }
            const auto unit = [](double x) { return std::floor(x * 4096 + 0.5); };
            const auto dx = unit(ball.position.x) - unit(c.position.x);
            const auto dy = unit(ball.position.y) - unit(c.position.y);
            const auto dz = unit(ball.position.z) - unit(c.position.z);
            const bool moved = dx != 0 || dy != 0 || dz != 0;
            const bool turned = packed_angle(ball.yaw) != packed_angle(sent.yaw) ||
                                packed_angle(ball.pitch) != packed_angle(sent.pitch);
            const auto fits = [](double x) { return x >= INT16_MIN && x <= INT16_MAX; };
            if (!fits(dx) || !fits(dy) || !fits(dz) || c.grounded != ball.grounded) {
                out.send(peer, packet(wire_, "entity_position_sync").varint(*number)
                    .f64(ball.position.x).f64(ball.position.y).f64(ball.position.z)
                    .f64(ball.velocity.x).f64(ball.velocity.y).f64(ball.velocity.z)
                    .f32(ball.yaw).f32(ball.pitch).boolean(ball.grounded).take());
            } else if (moved || turned) {
                auto w = packet(wire_, !moved ? "move_entity_rot" : turned ? "move_entity_pos_rot" : "move_entity_pos");
                w.varint(*number);
                if (moved) w.i16(static_cast<std::int16_t>(dx)).i16(static_cast<std::int16_t>(dy)).i16(static_cast<std::int16_t>(dz));
                if (turned) w.angle(ball.yaw).angle(ball.pitch);
                out.send(peer, w.boolean(ball.grounded).take());
            }
            c.position = ball.position;
            c.grounded = ball.grounded;
            sent.yaw = ball.yaw;
            sent.pitch = ball.pitch;
        }
    }
}

void EntityView::burst_throw(Target target, net::Outbox& out, std::size_t& staged) const {
    if (!throws_.contains(target)) return;
    for (auto peer : subscribers_.at(target)) {
        const auto id = network_id(peer, target);
        if (!id) continue;
        out.send(peer, wire_.entity_event(*id, 3));
        if (++staged == 4096) {
            out.flush();
            staged = 0;
        }
    }
}

void EntityView::display_arrow(Observer& observer, Candidate& c, const Entity& e, net::Outbox& out, bool born,
                               const Shooter& shooter) {
    const auto viewer = observer.id;
    const auto& arrow = e.arrow();
    const auto& shot = *arrow.shot;
    const Target target{observer.camera.dimension, e.id};
    const bool burning = arrow.fire > 0 && !born;
    if (!c.visible) {
        if (!c.number) c.number = number_for(observer, target);
        const auto owner = shooter ? shooter(viewer, shot.owner) : std::nullopt;
        const auto& round = shot.projectile;
        const auto type = wire_.arrow_type(round.item);
        out.send(viewer, packet(wire_, "bundle_delimiter").bytes());
        out.send(viewer, wire_.spawn_entity(c.number, display_uuid(e), type, e.position, shot.pitch, shot.yaw,
                                              0, owner.value_or(0), e.velocity));
        server::Wire::ArrowData data;
        if (burning) data.flags = 1;
        if (shot.critical) data.critical = true;
        if (arrow.in_ground) data.in_ground = true;
        if (!round.empty()) {
            if (const auto effects = server::arrow_effects(wire_.components(), round)) data.color = effects->color;
        }
        if (data.flags || data.critical || data.in_ground || data.color)
            out.send(viewer, wire_.arrow_metadata(c.number, data));
        if (wire_.protocol() == 769) out.send(viewer, wire_.entity_motion(c.number, e.velocity));
        out.send(viewer, packet(wire_, "bundle_delimiter").bytes());
        c.flight = std::make_unique<Flight>(e.velocity, shot.yaw, shot.pitch, burning, shot.critical, arrow.in_ground,
                                            data.color);
        c.position = e.position;
        c.grounded = e.on_ground;
        observer.visible.emplace(c.number, e.id);
        c.visible = true;
        if (arrow_starts_.try_emplace(target, publication_).second)
            arrow_updates_[publication_ % arrow_interval].insert(target);
        return;
    }

    auto& sent = *c.flight;
    server::Wire::ArrowData data;
    if (sent.burning != burning) data.flags = burning ? 1 : 0;
    if (sent.critical != shot.critical) data.critical = shot.critical;
    if (sent.stuck != arrow.in_ground) data.in_ground = arrow.in_ground;
    const bool changed = data.flags || data.critical || data.in_ground;
    const auto elapsed = publication_ - arrow_starts_.at(target);
    if (!changed && (!elapsed || elapsed % arrow_interval)) return;

    if (changed_speed(e.velocity, sent.velocity)) {
        out.send(viewer, wire_.entity_motion(c.number, e.velocity));
        sent.velocity = e.velocity;
    }
    const auto unit = [](double n) { return std::floor(n * 4096 + .5); };
    const auto dx = unit(e.position.x) - unit(c.position.x);
    const auto dy = unit(e.position.y) - unit(c.position.y);
    const auto dz = unit(e.position.z) - unit(c.position.z);
    const auto fits = [](double n) { return n >= INT16_MIN && n <= INT16_MAX; };
    if (fits(dx) && fits(dy) && fits(dz) && c.grounded == e.on_ground) {
        out.send(viewer, packet(wire_, "move_entity_pos_rot").varint(c.number)
            .i16(static_cast<std::int16_t>(dx)).i16(static_cast<std::int16_t>(dy)).i16(static_cast<std::int16_t>(dz))
            .angle(shot.yaw).angle(shot.pitch).boolean(e.on_ground).take());
    } else {
        out.send(viewer, packet(wire_, "entity_position_sync").varint(c.number)
            .f64(e.position.x).f64(e.position.y).f64(e.position.z)
            .f64(e.velocity.x).f64(e.velocity.y).f64(e.velocity.z)
            .f32(shot.yaw).f32(shot.pitch).boolean(e.on_ground).take());
    }
    if (changed) out.send(viewer, wire_.arrow_metadata(c.number, data));
    if (data.flags && burning) out.send(viewer, wire_.entity_motion(c.number, e.velocity));
    sent.burning = burning;
    sent.critical = shot.critical;
    sent.stuck = arrow.in_ground;
    c.position = e.position;
    c.grounded = e.on_ground;
}

void EntityView::fade_shot(Target target, net::Outbox& out, std::size_t& staged) {
    const auto watchers = subscribers_.find(target);
    if (watchers == subscribers_.end()) return;
    server::Wire::ArrowData clear;
    clear.color = -1;
    for (auto id : watchers->second) {
        const auto number = network_id(id, target);
        if (!number) continue;
        auto& flight = observers_.at(slot(id)).candidates.at(target.second).flight;
        if (!flight || !flight->color) continue;
        // Only send the effect to viewers who saw the original tint.
        out.send(id, wire_.entity_event(*number, 0));
        out.send(id, wire_.arrow_metadata(*number, clear));
        flight->color.reset();
        staged += 2;
        if (staged >= 4096) {
            out.flush();
            staged = 0;
        }
    }
}

void EntityView::finish_shot(Target target, net::Outbox& out) const {
    const auto watchers = subscribers_.find(target);
    if (watchers == subscribers_.end()) return;
    for (const auto id : watchers->second) {
        const auto& c = observers_.at(slot(id)).candidates.at(target.second);
        if (!c.visible || !c.flight) continue;
        // Bow breakage and the shooting sound separate the spawn bundle
        // from this first relative update. Late viewers only get a bundle.
        out.send(id, packet(wire_, "move_entity_pos_rot").varint(c.number).i16(0).i16(0).i16(0)
            .angle(c.flight->yaw).angle(c.flight->pitch).boolean(c.grounded).take());
        if (c.flight->critical || c.flight->color) {
            server::Wire::ArrowData data;
            if (c.flight->critical) data.critical = true;
            data.color = c.flight->color;
            out.send(id, wire_.arrow_metadata(c.number, data));
        }
    }
}

void EntityView::defer_fire_flag(Target target, contracts::Tick tick, bool previously_burning) {
    // The tracked fire bit belongs to the start of this body turn.
    // Multiple contacts in one turn must retain the original state.
    if (subscribers_.contains(target)) {
        auto [it, fresh] = fire_updates_.try_emplace(target, tick, previously_burning);
        if (!fresh && it->second.tick != tick) it->second = {tick, previously_burning};
    }
}

void EntityView::splash_effect(Target target, contracts::Tick due) {
    // Established viewers see particles on the animal's own turn. A new
    // subscription always receives the complete current state.
    if (subscribers_.contains(target)) splash_updates_[target] = due;
}

void EntityView::Wound::track_effects(const std::vector<gameplay::effects::Effect>& effects, bool fire,
                                     server::Wire::PlayerData& changes) {
    std::uint8_t next_flags = fire ? 1 : 0;
    bool next_ambient = !effects.empty();
    std::vector<gameplay::effects::Particle> visible;
    for (const auto& effect : effects) {
        next_flags |= gameplay::effects::shared_flag(effect.id);
        if (!effect.levels.front().particles) continue;
        visible.push_back(gameplay::effects::particle(effect.id));
        next_ambient &= effect.levels.front().ambient;
    }
    if (flags != next_flags) changes.flags = flags = next_flags;
    if (ambient != next_ambient) changes.ambient = ambient = next_ambient;
    const auto refreshed = std::exchange(refresh_effects, false);
    if (particles != visible || (refreshed && !visible.empty())) {
        particles = visible;
        changes.particles = std::move(visible);
    }
}

void EntityView::display_endermite(Observer& observer, Candidate& c, const Entity& e, net::Outbox& out,
                                    bool born, std::vector<BirthUpdate>* pending) {
    const auto to = observer.id;
    const auto& mite = e.endermite();
    const Target target{observer.camera.dimension, e.id};
    const auto embedded = embedded_.find(target);
    const auto count = embedded == embedded_.end() ? 0 : embedded->second.count;
    const auto fire = mite.activity.arrow_fire;
    const auto& effects = e.animal_effects();
    if (!c.wound && (count || fire || !effects.empty())) c.wound = std::make_unique<Wound>();
    const auto attributes = Motion::read(effects);
    const auto previous = c.wound ? std::exchange(c.wound->motion, attributes) : Motion{};
    server::Wire::PlayerData living{};
    if (!c.visible || c.animal_health != mite.health) {
        if (mite.health == 0) living.pose = 7;
        living.health = mite.health;
    }
    if (c.wound) {
        auto& seen = *c.wound;
        if (seen.count != count) living.arrows = seen.count = count;
        const auto pot = fire_updates_.find(target);
        // A fresh arrow can light a body after its turn. A longer
        // fire or another arrow while burning must not clear the flag.
        const bool burning = c.visible && pot != fire_updates_.end() ? pot->second.previous :
                             fire == 100 ? bool(seen.flags & 1) : fire != 0;
        if (!c.visible || (seen.refresh_effects || (!seen.direct && !splash_updates_.contains(target))))
            seen.track_effects(effects, burning, living);
    }
    const bool changed = living.health || living.flags || living.arrows || living.particles || living.ambient;
    if (!c.visible) {
        if (!c.number) c.number = number_for(observer, target);
        const auto type = tables_.entity_type(gameplay::entity_kind_name(e.kind)).value();
        const auto delimiter = packet(wire_, "bundle_delimiter").take();
        auto data = wire_.player_data(c.number, living);
        out.send(to, delimiter);
        out.send(to, wire_.spawn_entity(c.number, display_uuid(e), type, e.position, mite.pitch, mite.yaw,
                                        mite.head_yaw, 0, e.velocity));
        out.send(to, data);
        // The default movement speed follows the first simulated step.
        // A returning observer needs it in the initial bundle.
        constexpr float speed = .25f;
        const bool defer = born && !speed_changed(attributes, {});
        c.animal = defer ? AnimalState::awaiting_speed : AnimalState::current;
        if (defer) {
            initial_speeds_.push_back({to, target, c.number, speed});
            if (attributes.jump_boost) out.send(to, animal_speed(wire_, c.number, speed, attributes, Motion{}));
        } else out.send(to, animal_speed(wire_, c.number, speed, attributes));
        out.send(to, delimiter);
        observer.visible.emplace(c.number, e.id);
        c.visible = true;
        c.walk = std::make_unique<Walk>(e.velocity, mite.yaw, mite.head_yaw, mite.pitch, e.last_tick);
        // Only the first appearance repeats the health after the
        // pearl has landed. A later subscription gets one bundle.
        if (born) {
            if (pending) pending->push_back({target, to, c.number, e.on_ground, std::move(data)});
            else {
                out.send(to, vertical_move(wire_, c.number, 0, e.on_ground));
                out.send(to, data);
            }
        }
    } else {
        auto& walk = *c.walk;
        const auto contact = c.wound ? c.wound->melee_velocity : std::nullopt;
        const bool fresh = c.wound && c.wound->fresh;
        const auto speed = contact.value_or(e.velocity);
        const bool moved = changed_speed(speed, walk.sent);
        const auto motion = fresh || moved ? wire_.entity_motion(c.number, speed) : protocol::Bytes{};
        if (moved || (fresh && c.wound->direct)) out.send(to, motion);
        walk.sent = speed;
        if (!contact) {
            const auto movement = walk_update(wire_, c.number, e, c.position, walk.yaw, c.grounded, walk.pitch);
            if (!movement.empty()) out.send(to, movement);
        }
        if (changed) out.send(to, wire_.player_data(c.number, living));
        if (previous != attributes) {
            out.send(to, animal_speed(wire_, c.number, .25f, attributes, previous));
            if (speed_changed(attributes, previous)) c.animal = AnimalState::current;
        }
        if (fresh) out.send(to, motion);
        if (c.wound) {
            auto& seen = *c.wound;
            seen.hit = seen.direct = seen.fresh = seen.thrown = false;
            seen.melee_velocity.reset();
            if (!seen.flags && !seen.count && effects.empty() && seen.particles.empty() && !seen.ambient) c.wound.reset();
        }
        if (contact) {
            // The melee impulse precedes the pass that tracks movement
            // and drag from the contact position.
            c.animal_health = mite.health;
            return;
        }
        if (packed_angle(mite.head_yaw) != packed_angle(walk.head))
            out.send(to, wire_.head_rotation(c.number, mite.head_yaw));
        walk.yaw = mite.yaw;
        walk.pitch = mite.pitch;
        walk.head = mite.head_yaw;
        walk.tick = e.last_tick;
    }
    c.animal_health = mite.health;
    c.position = e.position;
    c.grounded = e.on_ground;
}

void EntityView::display(Observer& observer, Candidate& c, const Entity& e, net::Outbox& out,
                         bool born, const Vec3* mate, std::vector<BirthUpdate>* family, bool defer_updates,
                         const Shooter& shooter, float first_head) {
    if (portal_view_) {
        if (e.kind == EntityKind::endermite) return display_endermite(observer, c, e, out, born, family);
        if (const auto* shot = player_throw(e))
            return display_throw(observer, c, e, *shot, out, born, family, shooter);
    }
    if (portal_view_ && e.kind == EntityKind::arrow && e.arrow().shot)
        return display_arrow(observer, c, e, out, born, shooter);
    const auto to = observer.id;
    const bool spawn = !c.visible;
    const bool summon = spawn && portal_view_ && e.command_summoned_item();
    const auto species = gameplay::animal_species(e.kind);
    // The integer injury field can represent several distinct health values.
    // Compare precisely what is sent to observers, including tiny positive HP.
    const auto attributes = portal_view_ && species
        ? Motion::read(e.animal_effects(), e.animal_effect_profile().detached) : Motion{};
    const auto health = !species ? 0.f : portal_view_ ? e.animal_health() : animal_defaults(*species).health;
    const bool hurt = !spawn && species && c.animal_health != health;
    const bool notified = c.wound && c.wound->hit;
    const bool direct = notified && c.wound->direct;
    const bool guarded = notified && !c.wound->fresh;
    const bool injured = notified ? !guarded : hurt && health < c.animal_health;
    // A fresh direct strike reports velocity twice around metadata.
    // During protection only an independently changed motion can repeat.
    const bool impulse = direct && !guarded;
    const bool thrown = impulse && c.wound->thrown;
    // A melee impulse is observed before the same turn's gravity and drag.
    // Keep only the current delivery's last direct hit on this tracked body.
    const auto speed = notified && c.wound->melee_velocity ? *c.wound->melee_velocity : e.velocity;
    const bool moved = c.wound && changed_speed(speed, c.wound->sent);
    // For a fixed animal the contact impulse and the result of the
    // first movement step belong to different tracker updates. A NoAI
    // body can lose speed without moving in the earlier protocol.
    const bool contact = notified && c.wound->melee_velocity.has_value();
    const bool displaced = !spawn && portal_view_ && species && c.wound && e.animal().fixed_profile() &&
        (contact || (!notified && !hurt && !e.animal().timers.no_ai &&
                     (moved || c.position != e.position || c.grounded != e.on_ground)));
    AnimalUpdate* impact{};
    const bool lead_motion = (injured && !notified) || impulse || (notified && moved);
    // A periodic arrow effect notifies its damage immediately. During
    // continuous simulation the viewer receives the resulting health
    // and motion at the next update, as it does for a fall. The last
    // step of a frozen clock sends these before returning.
    const bool pulse = notified && !direct && !guarded;
    if (defer_updates && hurt && (pulse || (!notified && injured && e.animal().injury.landed))) {
        animal_updates_.push_back({to, {observer.camera.dimension, e.id}, c.number, {},
                                   wire_.entity_motion(c.number, e.velocity), {}, lead_motion});
        impact = &animal_updates_.back();
    } else if (lead_motion) out.send(to, wire_.entity_motion(c.number, speed));
    if (thrown && c.wound->hatch_repeat) {
        out.send(to, vertical_move(wire_, c.number, 0, c.grounded));
        out.send(to, std::move(*c.wound->hatch_repeat));
        c.wound->hatch_repeat.reset();
    }
    const bool walking = portal_view_ && species && e.animal().activity.walking();
    // A newborn is already subject to gravity, even without a navigation target.
    const bool moving = walking || (portal_view_ && species &&
                                    e.animal().activity.origin == gameplay::animal::BreedOrigin::born);
    if (spawn) {
        if (!c.number) {
            const Target target{observer.camera.dimension, e.id};
            // The extra update belongs to the orb's first appearance. A
            // later observer of an already tracked orb only gets its spawn.
            if (!family && e.kind == EntityKind::experience_orb && wire_.orbs_are_entities() && e.orb().experience != 0) {
                const bool tracked = shared_last_ ? shared_numbers_.contains(target)
                    : std::ranges::any_of(subscribers_.at(target), [&](ConnId id) { return network_id(id, target).has_value(); });
                if (!tracked) pending_orb_values_.emplace(target, e.orb().experience);
            }
            c.number = number_for(observer, target);
        }
        if (family && born && e.kind == EntityKind::item) {
            // Ordered grants send all the birth bundles before their initial
            // movement and metadata repeats. Load and re-track stay ordinary.
            const auto& item = e.item();
            const auto& stack = item.stack;
            const auto type = tables_.item_id(mapping_.item_name(stack.item)).value();
            auto data = send_given_item(wire_, to, {c.number, display_uuid(e), e.position, e.velocity, item.rotation.yaw,
                                                     {type, stack.count, stack.damage, stack.components}}, out);
            family->push_back({{observer.camera.dimension, e.id}, to, c.number, e.on_ground, std::move(data)});
            c.stack = stack;
            c.position = e.position;
            c.grounded = e.on_ground;
            observer.visible.emplace(c.number, e.id);
            c.visible = true;
            return;
        }
        const auto type = tables_.entity_type(gameplay::entity_type_name(e.kind, gameplay::entity_payload(e))).value();
        if (e.kind == EntityKind::experience_orb) {
            if (family) out.send(to, packet(wire_, "bundle_delimiter").bytes());
            if (family && wire_.orbs_are_entities())
                out.send(to, wire_.spawn_entity(c.number, display_uuid(e), type, e.position, 0, 0, 0, 0, e.velocity));
            else
                out.send(to, wire_.experience_orb(c.number, display_uuid(e), type, e.position, e.orb().experience));
            if (family && !wire_.orbs_are_entities()) out.send(to, wire_.entity_motion(c.number, e.velocity));
        } else {
            std::int32_t data = 0;
            if (e.kind == EntityKind::falling_block) {
                if (!falling_blocks_) falling_blocks_.emplace(tables_, mapping_);
                data = falling_blocks_->wire(e.falling().carried);
            }
            if (species || summon) out.send(to, packet(wire_, "bundle_delimiter").bytes());
            if (moving) {
                const auto& brain = e.animal().activity;
                c.walk = std::make_unique<Walk>(e.velocity, brain.yaw, look_at_mate(brain, e.position, mate, {}), 0.f, e.last_tick);
                if (!walking && first_head) c.walk->head = first_head;
            }
            const bool hatched = portal_view_ && e.kind == EntityKind::chicken && e.animal().hatched;
            const auto yaw = walking ? c.walk->yaw : hatched ? e.animal().activity.yaw : 0.f;
            out.send(to, wire_.spawn_entity(c.number, display_uuid(e), type, e.position, 0,
                                            yaw, walking ? c.walk->head : first_head, data, e.velocity));
        }
        observer.visible.emplace(c.number, e.id);
        c.visible = true;
    } else if (moving) {
        // Feeding may start an approach on an already visible adult.
        // Keep its existing number and establish a known velocity once.
        const bool starting = !c.walk;
        if (starting) c.walk = std::make_unique<Walk>();
        auto& walk = *c.walk;
        // The first of the two injury packets already carries this velocity.
        const bool changed = starting || changed_speed(e.velocity, walk.sent);
        if (changed && !hurt && !notified) out.send(to, wire_.entity_motion(c.number, e.velocity));
        if (changed || hurt) walk.sent = e.velocity;
        auto motion = walk_update(wire_, c.number, e, c.position, walk.yaw, c.grounded);
        if (impact) impact->precursor = std::move(motion);
        else if (!motion.empty()) out.send(to, motion);
        const auto& brain = e.animal().activity;
        walk.yaw = brain.yaw;
        if (walking && e.last_tick != walk.tick) {
            if (c.animal == AnimalState::awaiting_speed && !speed_changed(attributes, {})) {
                out.send(to, animal_speed(wire_, c.number, animal_defaults(*species).speed));
                c.animal = AnimalState::current;
            }
            const auto head = look_at_mate(brain, c.position, mate, walk.head);
            if (packed_angle(head) != packed_angle(walk.head))
                out.send(to, wire_.head_rotation(c.number, head));
            walk.head = head;
            walk.tick = e.last_tick;
        } else if (!walking && !e.animal().hatched && e.last_tick != walk.tick && walk.head) {
            // The initial head offset of an egg child clears on its first turn.
            if (packed_angle(walk.head)) out.send(to, wire_.head_rotation(c.number, 0));
            walk.head = 0;
            walk.tick = e.last_tick;
        }
    } else if (!displaced && (e.position != c.position || e.on_ground != c.grounded)) {
        // Growth may move the feet vertically. Quantize both positions
        // before subtraction, including half units at negative heights.
        const auto unit = [](double y) { return std::floor(y * 4096 + 0.5); };
        const auto dy = species ? unit(e.position.y) - unit(c.position.y) : 0;
        if (species && e.position.x == c.position.x && e.position.z == c.position.z && dy >= INT16_MIN && dy <= INT16_MAX) {
            if (dy != 0 || e.on_ground != c.grounded)
                out.send(to, vertical_move(wire_, c.number, static_cast<std::int16_t>(dy), e.on_ground));
        } else {
            out.send(to, wire_.entity_position(c.number, e.position, 0, 0, e.on_ground));
        }
    }
    if (!displaced) {
        c.position = e.position;
        c.grounded = e.on_ground;
    }
    if (species) {
        const bool baby = e.animal().timers.age < 0;
        const bool age_changed = c.value != baby;
        const bool sheep = portal_view_ && *species == AnimalSpecies::sheep;
        const std::uint8_t coat = sheep ? e.animal().wool_color | (e.animal().sheared ? 0x10 : 0) : 0;
        std::optional<std::uint8_t> wool;
        if (coat != (spawn ? 0 : c.coat)) wool = coat;
        if (!spawn && !impact && (c.coat & 0x10) && !(coat & 0x10) && e.animal().timers.grazing && defer_updates) {
            // Always send initial metadata to a new viewer. An established
            // viewer gets the new coat in the following publication, before
            // any fresh shearing. The last step of a frozen clock is final.
            animal_updates_.push_back({to, {observer.camera.dimension, e.id}, c.number,
                                 animal_metadata(wire_, c.number, e.animal(), 0, false, false, false, wool)});
            c.coat = coat;
            wool.reset();
        }
        const bool controlled = e.animal().activity.origin == gameplay::animal::BreedOrigin::controlled;
        const float base = controlled ? 0.f : animal_defaults(*species).speed;
        server::Wire::PlayerData changes{};
        if (portal_view_) {
            const auto& state = e.animal();
            const auto& effects = e.animal_effects();
            const auto it = embedded_.find({observer.camera.dimension, e.id});
            const auto count = it == embedded_.end() ? 0 : it->second.count;
            const bool drifting = state.fixed_profile() && !state.timers.no_ai && e.velocity != Vec3{};
            if (!c.wound && (count || state.timers.arrow_fire || !effects.empty() || drifting))
                c.wound = std::make_unique<Wound>();
            if (c.wound) {
                auto& seen = *c.wound;
                // Attribute changes arrive on the impact step, even when
                // particles wait until the creature's next turn.
                const auto previous = std::exchange(seen.motion, attributes);
                if (!spawn && previous != attributes) {
                    out.send(to, animal_speed(wire_, c.number, base, attributes, previous));
                    if (speed_changed(attributes, previous)) c.animal = AnimalState::current;
                }
                if (seen.count != count) changes.arrows = seen.count = count;
                // Effects caused by an arrow enter tracked data on the
                // following animal turn. New subscriptions see the live state.
                const Target actor{observer.camera.dimension, e.id};
                if (spawn || seen.refresh_effects || (!direct && !splash_updates_.contains(actor))) {
                    const auto pot = fire_updates_.find(actor);
                    const auto burning = !spawn && pot != fire_updates_.end() ?
                        pot->second.previous : state.timers.arrow_fire != 0;
                    seen.track_effects(effects, burning, changes);
                }
                // A stationary NoAI body can still have a changing velocity.
                // Send it before new tracked data or at the end of a step.
                // Recovery has no second velocity or damage notification.
                const bool stationary = state.timers.no_ai && !moving && !spawn && !lead_motion && !injured;
                const bool recovery = stationary && defer_updates && hurt && health > c.animal_health;
                const bool refresh = stationary && moved && (!defer_updates || hurt || changes.flags ||
                    changes.ambient || changes.particles || changes.arrows);
                if (recovery) {
                    animal_updates_.push_back({to, {observer.camera.dimension, e.id}, c.number, {}});
                    impact = &animal_updates_.back();
                }
                if (refresh) {
                    auto motion = wire_.entity_motion(c.number, e.velocity);
                    if (recovery) impact->precursor = std::move(motion);
                    else out.send(to, motion);
                }
                if (spawn || lead_motion || injured || refresh) seen.sent = speed;
                seen.melee_velocity.reset();
                seen.hit = seen.fresh = seen.direct = seen.thrown = false;
            }
        }
        protocol::Bytes metadata;
        if (spawn || age_changed || hurt || wool || changes.flags || changes.ambient ||
            changes.particles || changes.arrows) {
            c.value = baby;
            c.coat = coat;
            c.animal_health = health;
            metadata = animal_metadata(wire_, c.number, e.animal(), health, spawn,
                                      age_changed, hurt, wool, &changes, portal_view_ ? species : std::nullopt);
            if (impact) {
                impact->primary = std::move(metadata);
                return;
            }
            out.send(to, metadata);
            if (injured) out.send(to, wire_.entity_motion(c.number, speed));
        } else if (thrown) {
            // A thrown item delivers both velocity frames even at unchanged
            // health. It has no embedded-arrow or damage metadata to add.
            out.send(to, wire_.entity_motion(c.number, speed));
        }
        if (displaced) {
            auto& sent = c.wound->sent;
            protocol::Bytes drag;
            if (changed_speed(e.velocity, sent)) {
                drag = wire_.entity_motion(c.number, e.velocity);
                sent = e.velocity;
            }
            auto step = walk_update(wire_, c.number, e, c.position, e.animal().activity.yaw, c.grounded);
            c.position = e.position;
            c.grounded = e.on_ground;
            if (step.empty() && drag.empty()) return;
            if (defer_updates) {
                // One delivery owns both frames. A camera leaving its range
                // before the next update must invalidate them together.
                if (step.empty()) step.swap(drag);
                animal_updates_.push_back({to, {observer.camera.dimension, e.id}, c.number,
                                           std::move(step), {}, std::move(drag)});
            } else {
                if (!drag.empty()) out.send(to, drag);
                if (!step.empty()) out.send(to, step);
            }
            return;
        }
        if (!spawn) return;
        // A zero-speed override is already tracked inside the first
        // bundle and sent again with the initial metadata. Default speeds
        // appear on the next tick. Returning viewers see one complete bundle.
        const bool defer = born && !controlled && !speed_changed(attributes, {});
        c.animal = defer ? AnimalState::awaiting_speed : AnimalState::current;
        if (!defer) out.send(to, animal_speed(wire_, c.number, base, attributes));
        else if (attributes.jump_boost) out.send(to, animal_speed(wire_, c.number, base, attributes, Motion{}));
        out.send(to, packet(wire_, "bundle_delimiter").bytes());
        if (born) {
            if (family) {
                family->push_back({{observer.camera.dimension, e.id}, to, c.number, e.on_ground, std::move(metadata),
                                   e.kind == EntityKind::chicken && e.animal().hatched});
            } else {
                out.send(to, vertical_move(wire_, c.number, 0, e.on_ground));
                out.send(to, metadata);
            }
            if (controlled) out.send(to, animal_speed(wire_, c.number, 0, attributes));
            else if (defer) initial_speeds_.push_back({to, {observer.camera.dimension, e.id}, c.number, base});
        }
    } else if (e.kind == EntityKind::item && (spawn || c.stack != e.item().stack)) {
        const auto& s = e.item().stack;
        const auto item = tables_.item_id(mapping_.item_name(s.item)).value();
        // A new observer needs the persistent flag. Changes to the stack
        // alone leave the existing client's gravity setting untouched.
        const auto metadata = wire_.item_metadata(c.number, {item, s.count, s.damage, s.components},
                                                   spawn && e.item().no_gravity);
        out.send(to, metadata);
        if (summon) {
            if (wire_.protocol() == 769) out.send(to, wire_.entity_motion(c.number, e.velocity));
            out.send(to, packet(wire_, "bundle_delimiter").bytes());
            // A retracked summon needs the current state only. During
            // creation the first movement carries the same metadata again.
            if (born) {
                out.send(to, vertical_move(wire_, c.number, 0, e.on_ground));
                out.send(to, metadata);
            }
        }
        c.stack = s;
    } else if (e.kind == EntityKind::primed_tnt && (spawn || c.value != e.tnt().fuse)) {
        out.send(to, wire_.tnt_metadata(c.number, e.tnt().fuse));
        c.value = e.tnt().fuse;
    } else if (e.kind == EntityKind::experience_orb && wire_.orbs_are_entities() &&
               (spawn ? e.orb().experience != 0 : c.value != e.orb().experience)) {
        out.send(to, wire_.orb_metadata(c.number, e.orb().experience));
        c.value = e.orb().experience;
    }
    if (family && spawn && e.kind == EntityKind::experience_orb) {
        out.send(to, packet(wire_, "bundle_delimiter").bytes());
        protocol::Bytes metadata;
        if (wire_.orbs_are_entities()) metadata = wire_.orb_metadata(c.number, e.orb().experience);
        family->push_back({{observer.camera.dimension, e.id}, to, c.number, e.on_ground, std::move(metadata)});
    }
}

void EntityView::publish(const runtime::Engine& engine, net::Outbox& out, const Blocks& blocks,
                         const std::function<void()>& events, bool paused_after_tick, const Shooter& shooter,
                         const FrozenCoats* coats) {
    ++publication_;
    auto changes = chunks_.publish(engine, out);
    if (blocks) blocks(changes);
    if (!pending_orb_values_.empty() && published_ != engine.time()) {
        if (published_ && engine.time() == *published_ + 1) {
            for (const auto& [target, value] : pending_orb_values_) {
                const auto audience = subscribers_.find(target);
                if (audience == subscribers_.end()) continue;
                for (auto id : audience->second)
                    if (auto number = network_id(id, target)) out.send(id, wire_.orb_metadata(*number, value));
            }
        }
        pending_orb_values_.clear();
    }
    if (!animal_updates_.empty() && (published_ != engine.time() || paused_after_tick)) {
        for (const auto& update : animal_updates_) {
            if (network_id(update.viewer, update.target) != update.number) continue;
            const auto& camera = observers_.at(slot(update.viewer)).camera;
            const auto current = engine.entity(update.target.first, update.target.second);
            if (!current || !gameplay::animal_species(current->kind) || !in_range(camera, *current) ||
                !chunks_.watching(update.viewer, {camera.dimension, chunk_of(block_of(current->position))})) continue;
            if (update.lead_motion && !update.motion.empty()) out.send(update.viewer, update.motion);
            if (!update.precursor.empty()) out.send(update.viewer, update.precursor);
            out.send(update.viewer, update.primary);
            if (!update.motion.empty()) out.send(update.viewer, update.motion);
        }
        animal_updates_.clear();
    }
    // Embedded arrows decay on world time. Advance the sparse deadlines
    // before processing new impacts, even if no observer is currently close.
    while (!expiry_.empty() && expiry_.begin()->first <= engine.time()) {
        const auto [time, target] = *expiry_.begin();
        expiry_.erase(expiry_.begin());
        auto& state = embedded_.at(target);
        if (--state.count) {
            state.started = time;
            state.due = time + AvatarView::arrow_lifetime(state.count);
            expiry_.emplace(state.due, target);
        } else embedded_.erase(target);
        if (const auto audience = subscribers_.find(target); audience != subscribers_.end())
            for (auto peer : audience->second) changes.introduced[peer].insert(target.second);
    }
    const auto due = published_ != engine.time() ? initial_speeds_.size() : 0;
    const bool carry = !animal_updates_.empty();
    if (!throws_.empty()) move_throws(out);
    if (events) events();
    if (observers_.empty()) {
        animal_updates_.clear();
        splash_updates_.clear();
        fire_updates_.clear();
        initial_speeds_.clear();
        published_ = engine.time();
        return;
    }
    auto& pending = changes.introduced;
    std::erase_if(fire_updates_, [&](const auto& change) {
        const auto& [target, fire] = change;
        if (fire.tick >= engine.time()) return false;
        if (const auto audience = subscribers_.find(target); audience != subscribers_.end()) {
            for (auto peer : audience->second) pending[peer].insert(target.second);
        }
        return true;
    });
    std::erase_if(splash_updates_, [&](const auto& change) {
        const auto& [target, due_tick] = change;
        if (due_tick > engine.time()) return false;
        if (const auto audience = subscribers_.find(target); audience != subscribers_.end()) {
            for (auto peer : audience->second) {
                auto& c = observers_.at(slot(peer)).candidates.at(target.second);
                if (!c.visible) continue;
                if (!c.wound) c.wound = std::make_unique<Wound>();
                c.wound->refresh_effects = true;
                pending[peer].insert(target.second);
            }
        }
        return true;
    });
    if (coats) {
        for (auto target : coats->changed)
            if (const auto it = subscribers_.find(target); it != subscribers_.end())
                for (auto peer : it->second) pending[peer].insert(target.second);
    }
    // Shooting schedules updates in publication time, including periods
    // when only the cameras advance. A new viewer joins the existing cycle.
    for (auto target : arrow_updates_[publication_ % arrow_interval]) {
        if (arrow_starts_.at(target) == publication_) continue;
        for (auto viewer : subscribers_.at(target))
            if (network_id(viewer, target)) pending[viewer].insert(target.second);
    }
    for (auto& [_, observer] : observers_) {
        if (!observer.moved && !changes.forgot.contains(observer.id)) continue;
        for (const auto& [id, candidate] : observer.candidates) pending[observer.id].insert(id);
        observer.moved = false;
    }

    // Resolve a changed entity once, including when many cameras move on
    // the same tick. The old and new columns can have disjoint audiences.
    std::map<Target, std::optional<Entity>> snapshots;
    auto read = [&](Target target) -> const std::optional<Entity>& {
        auto [it, fresh] = snapshots.try_emplace(target);
        if (fresh) {
            auto& image = it->second;
            image = engine.entity(target.first, target.second);
            if (coats && image && image->kind == EntityKind::sheep) {
                if (const auto color = coats->colors.find(target); color != coats->colors.end())
                    image->animal().wool_color = color->second;
            }
        }
        return it->second;
    };
    if (published_ != engine.time()) {
        for (auto target : engine.changes().entities) {
            const auto [dimension, id] = target;
            if (const auto it = subscribers_.find(target); it != subscribers_.end())
                for (auto peer : it->second) pending[peer].insert(id);
            if (const auto& e = read(target))
                for (auto peer : chunks_.watchers({dimension, chunk_of(block_of(e->position))}))
                    pending[peer].insert(id);
        }
        published_ = engine.time();
    }

    for (const auto& [peer, ids] : pending) {
        auto& observer = observers_.at(slot(peer));
        const auto level = observer.camera.dimension;
        std::vector<std::int32_t> removed;
        std::vector<const Entity*> shown;
        for (auto id : ids) {
            const Target target{level, id};
            const auto& e = read(target);
            const bool watched = e && !e->returns && chunks_.watching(peer, {level, chunk_of(block_of(e->position))});
            auto& candidates = observer.candidates;
            const auto [it, added] = watched ? candidates.try_emplace(id) : std::pair{candidates.find(id), false};
            if (it == candidates.end()) continue;
            if (added) subscribers_[target].insert(peer);
            auto& c = it->second;
            if (watched) {
                bool visible = in_range(observer.camera, *e);
                if (observer.held_item_distance && e->kind == EntityKind::item) {
                    if (!added && c.position.x == e->position.x && c.position.z == e->position.z) {
                        visible = c.visible;
                    } else if (added && visible && observer.held_item_distance < observer.camera.view_distance) {
                        // A newly sent column can reintroduce old items. Keep
                        // their previous limit until movement. Ordered births
                        // were already announced using the new preference.
                        const auto sent = changes.delivered.find({level, chunk_of(block_of(e->position))});
                        if (sent != changes.delivered.end() && sent->second.contains(peer)) {
                            auto camera = observer.camera;
                            camera.view_distance = observer.held_item_distance;
                            visible = in_range(camera, *e);
                        }
                    }
                }
                if (visible) {
                    shown.push_back(&*e);
                    continue;
                }
                // Remember the position even when this item was never shown.
                if (e->kind == EntityKind::item) c.position = e->position;
            }
            if (c.visible) {
                // These animals leave the tracker one at a time. Preserve
                // the existing batches for all unrelated entity kinds.
                if (c.animal == AnimalState::none) removed.push_back(c.number);
                else out.send(peer, wire_.remove_entities({c.number}));
                observer.visible.erase(c.number);
                c.visible = false;
                c.walk.reset();
                c.wound.reset();
                c.flight.reset();
            }
            if (!watched) {
                unsubscribe(peer, target);
                candidates.erase(it);
            }
        }
        // Retire old references before announcing new identities. A live
        // candidate leaving distance alone keeps its number for re-entry.
        if (!removed.empty()) out.send(peer, wire_.remove_entities(removed));
        // Both partners advance a love timer and therefore appear in the
        // same change feed. A new viewer also gets the visible snapshots.
        // Never read a new column or resolve a hidden target for a look.
        std::map<std::pair<EntityKind, entity::Uuid>, Vec3> mates;
        if (portal_view_ && std::ranges::any_of(shown, [](const Entity* e) {
                return gameplay::animal_species(e->kind) && e->animal().activity.walking();
            })) {
            for (const auto* e : shown)
                if (gameplay::animal_species(e->kind)) mates.emplace(std::pair{e->kind, e->uuid}, e->position);
        }
        for (const auto* e : shown) {
            const auto mate = mates.empty() || !gameplay::animal_species(e->kind) ?
                mates.end() : mates.find({e->kind, e->animal().activity.target});
            display(observer, observer.candidates.at(e->id), *e, out, false,
                    mate == mates.end() ? nullptr : &mate->second, nullptr, !paused_after_tick, shooter);
        }
    }

    // A camera-only publication can remove an animal while an update
    // is pending. Drop that subscription now, before the same network
    // number can be used for a new appearance with the current state.
    if (carry) {
        std::erase_if(animal_updates_, [&](const auto& update) {
            return network_id(update.viewer, update.target) != update.number;
        });
    }

    // New announcements above belong to the following tick. Verify the
    // original viewer and number even when the logical ID was reused.
    for (std::size_t i = 0; i < due; ++i) {
        const auto& initial = initial_speeds_[i];
        if (network_id(initial.viewer, initial.target) != initial.number) continue;
        auto& c = observers_.at(slot(initial.viewer)).candidates.at(initial.target.second);
        if (c.animal != AnimalState::awaiting_speed) continue;
        c.animal = AnimalState::current;
        out.send(initial.viewer, animal_speed(wire_, initial.number, initial.speed));
    }
    if (due) initial_speeds_.erase(initial_speeds_.begin(), initial_speeds_.begin() + due);
}

} // namespace circuit::view
