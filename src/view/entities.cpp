// SPDX-License-Identifier: AGPL-3.0-only
#include "entities.hpp"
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

// Stationary chickens, cows and sheep have no custom health or equipment.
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
                                float health, bool initial, bool age_changed, bool hurt) {
    auto w = packet(wire, "set_entity_data");
    w.varint(id);
    const bool baby = state.timers.age < 0;
    if (initial && state.no_gravity) w.u8(5).varint(8).boolean(true);
    if (initial || hurt) {
        if (health == 0) w.u8(6).varint(21).varint(7); // dying
        w.u8(9).varint(3).f32(health);
    }
    if (initial && state.timers.no_ai) w.u8(15).varint(0).u8(1);
    // Damage alone does not change the age flag.
    if (initial ? baby : age_changed) w.u8(16).varint(8).boolean(baby);
    return w.u8(0xff).take();
}

protocol::Bytes animal_speed(const server::Wire& wire, std::int32_t id, float speed) {
    // Same movement_speed IDs as player attributes, with the species base.
    const int movement_speed = wire.ids().protocol() >= 772 ? 22 : 21;
    return packet(wire, "update_attributes").varint(id).varint(1).varint(movement_speed).f64(speed).varint(0).take();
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
                            Vec3 old, float old_yaw, bool was_grounded) {
    const auto yaw = e.animal().activity.yaw;
    const auto unit = [](double x) { return std::floor(x * 4096 + 0.5); };
    const auto dx = unit(e.position.x) - unit(old.x), dy = unit(e.position.y) - unit(old.y);
    const auto dz = unit(e.position.z) - unit(old.z);
    const auto fits = [](double d) { return d >= INT16_MIN && d <= INT16_MAX; };
    if (e.on_ground != was_grounded || !fits(dx) || !fits(dy) || !fits(dz)) {
        return packet(wire, "entity_position_sync").varint(id)
            .f64(e.position.x).f64(e.position.y).f64(e.position.z)
            .f64(e.velocity.x).f64(e.velocity.y).f64(e.velocity.z)
            .f32(yaw).f32(0.f).boolean(e.on_ground).take();
    }
    const bool moved = dx != 0 || dy != 0 || dz != 0;
    const bool turned = packed_angle(yaw) != packed_angle(old_yaw);
    if (!moved && !turned) return {};
    auto w = packet(wire, !moved ? "move_entity_rot" : turned ? "move_entity_pos_rot" : "move_entity_pos");
    w.varint(id);
    if (moved) w.i16(static_cast<std::int16_t>(dx)).i16(static_cast<std::int16_t>(dy)).i16(static_cast<std::int16_t>(dz));
    if (turned) w.angle(yaw).angle(0.f);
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
    if (item_tracking_limits_ && e.kind == EntityKind::item) {
        // Item tracking uses the horizontal distance, including the boundary.
        // A sent column can extend beyond the effective view distance.
        limit = std::min(limit, 96.0);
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
    if (it->second.empty()) subscribers_.erase(it);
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

void EntityView::finish_births(const std::vector<BirthUpdate>& updates, net::Outbox& out) const {
    for (const auto& entry : updates) {
        if (network_id(entry.viewer, entry.target) != entry.number) continue;
        out.send(entry.viewer, vertical_move(wire_, entry.number, 0, entry.grounded));
        if (!entry.metadata.empty()) out.send(entry.viewer, entry.metadata);
    }
}

void EntityView::display(Observer& observer, Candidate& c, const Entity& e, net::Outbox& out,
                         bool born, const Vec3* mate, std::vector<BirthUpdate>* family) {
    const auto to = observer.id;
    const bool spawn = !c.visible;
    const bool summon = spawn && portal_view_ && e.command_summoned_item();
    const auto species = gameplay::animal_species(e.kind);
    const auto damage = portal_view_ && species ? e.animal().injury.damage : 0;
    const bool hurt = !spawn && species && c.animal_damage != damage;
    if (hurt) out.send(to, wire_.entity_motion(c.number, e.velocity));
    const bool walking = portal_view_ && e.kind == EntityKind::cow &&
                         e.animal().activity.walking();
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
            if (walking) {
                const auto& brain = e.animal().activity;
                c.walk = std::make_unique<Walk>(e.velocity, brain.yaw, look_at_mate(brain, e.position, mate, {}), e.last_tick);
            }
            out.send(to, wire_.spawn_entity(c.number, display_uuid(e), type, e.position, 0,
                                            walking ? c.walk->yaw : 0, walking ? c.walk->head : 0, data, e.velocity));
        }
        observer.visible.emplace(c.number, e.id);
        c.visible = true;
    } else if (walking) {
        // Feeding may start an approach on an already visible adult.
        // Keep its existing number and establish a known velocity once.
        const bool starting = !c.walk;
        if (starting) c.walk = std::make_unique<Walk>();
        auto& walk = *c.walk;
        if (starting || changed_speed(e.velocity, walk.sent)) {
            out.send(to, wire_.entity_motion(c.number, e.velocity));
            walk.sent = e.velocity;
        }
        auto motion = walk_update(wire_, c.number, e, c.position, walk.yaw, c.grounded);
        if (!motion.empty()) out.send(to, motion);
        const auto& brain = e.animal().activity;
        walk.yaw = brain.yaw;
        if (e.last_tick != walk.tick) {
            if (c.animal == AnimalState::awaiting_speed) {
                out.send(to, animal_speed(wire_, c.number, animal_defaults(*species).speed));
                c.animal = AnimalState::current;
            }
            const auto head = look_at_mate(brain, c.position, mate, walk.head);
            if (packed_angle(head) != packed_angle(walk.head))
                out.send(to, wire_.head_rotation(c.number, head));
            walk.head = head;
            walk.tick = e.last_tick;
        }
    } else if (e.position != c.position || e.on_ground != c.grounded) {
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
    c.position = e.position;
    c.grounded = e.on_ground;
    if (species) {
        const bool baby = e.animal().timers.age < 0;
        const bool age_changed = c.value != baby;
        if (!spawn && !age_changed && !hurt) return;
        c.value = baby;
        c.animal_damage = static_cast<std::uint8_t>(damage);
        const auto defaults = animal_defaults(*species);
        const auto metadata = animal_metadata(wire_, c.number, e.animal(), defaults.health - damage, spawn, age_changed, hurt);
        out.send(to, metadata);
        if (hurt) out.send(to, wire_.entity_motion(c.number, e.velocity));
        if (!spawn) return;

        // A zero-speed override is already tracked inside the first
        // bundle and sent again with the initial metadata. Default speeds
        // appear on the next tick. Returning viewers see one complete bundle.
        const bool controlled = e.animal().activity.origin == gameplay::animal::BreedOrigin::controlled;
        c.animal = born && !controlled ? AnimalState::awaiting_speed : AnimalState::current;
        if (!born || controlled) out.send(to, animal_speed(wire_, c.number, controlled ? 0.f : defaults.speed));
        out.send(to, packet(wire_, "bundle_delimiter").bytes());
        if (born) {
            if (family) {
                family->push_back({{observer.camera.dimension, e.id}, to, c.number, e.on_ground, metadata});
            } else {
                out.send(to, vertical_move(wire_, c.number, 0, e.on_ground));
                out.send(to, metadata);
            }
            if (controlled) out.send(to, animal_speed(wire_, c.number, 0));
            else initial_speeds_.push_back({to, {observer.camera.dimension, e.id}, c.number, defaults.speed});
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
                         const std::function<void()>& events) {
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
    const auto due = published_ != engine.time() ? initial_speeds_.size() : 0;
    if (events) events();
    if (observers_.empty()) {
        initial_speeds_.clear();
        published_ = engine.time();
        return;
    }
    auto& pending = changes.introduced;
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
        if (fresh) it->second = engine.entity(target.first, target.second);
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
        std::map<entity::Uuid, Vec3> cows;
        if (portal_view_ && std::ranges::any_of(shown, [](const Entity* e) {
                return e->kind == EntityKind::cow && e->animal().activity.walking();
            })) {
            for (const auto* e : shown)
                if (e->kind == EntityKind::cow) cows.emplace(e->uuid, e->position);
        }
        for (const auto* e : shown) {
            const auto mate = cows.empty() || e->kind != EntityKind::cow ?
                cows.end() : cows.find(e->animal().activity.target);
            display(observer, observer.candidates.at(e->id), *e, out, false, mate == cows.end() ? nullptr : &mate->second);
        }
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
