// SPDX-License-Identifier: AGPL-3.0-only
#include "entities.hpp"
#include <algorithm>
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

bool in_range(EntityView::Camera camera, Vec3 pos) {
    const auto dx = pos.x - camera.position.x, dz = pos.z - camera.position.z;
    const double limit = camera.tracking_distance;
    return dx * dx + dz * dz <= limit * limit;
}

protocol::Uuid display_uuid(const Entity& e) {
    if (e.uuid != entity::Uuid{}) return {e.uuid.high, e.uuid.low};
    // Unmigrated worlds have no persistent UUID. Keep the first server's
    // wire-only fallback and never write it back into the simulation.
    return {0x43697263756974ULL, e.id.value};
}
} // namespace

EntityView::EntityView(const VersionBundle& bundle, std::int32_t first_entity, std::size_t soft_limit,
                       const std::vector<server::RegistryEntries>* standard, ChunkProjection projection,
                       std::string_view flat_biome)
    : chunks_(bundle, soft_limit, standard, projection, flat_biome), wire_(bundle.protocol),
      tables_(*protocol::ContentTables::for_protocol(bundle.protocol)),
      mapping_(*evidence::ContentMapping::for_game_version(bundle.schema.content_release)),
      first_(static_cast<std::uint32_t>(first_entity)) {
    if (first_entity < 2) throw std::invalid_argument("reserve a network ID for the player");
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
    if (camera == observer.camera) return;
    chunks_.move(id, center(camera), camera.view_distance);
    // Respawn discards the client-side world but keeps the connection.
    if (camera.dimension != observer.camera.dimension) clear(observer);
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

void EntityView::display(Observer& observer, Candidate& c, const Entity& e, net::Outbox& out) {
    const auto to = observer.id;
    const bool spawn = !c.visible;
    if (spawn) {
        if (!c.number) {
            const Target target{observer.camera.dimension, e.id};
            // The extra update belongs to the orb's first appearance. A
            // later observer of an already tracked orb only gets its spawn.
            if (e.kind == EntityKind::experience_orb && wire_.orbs_are_entities() && e.orb().experience != 0) {
                const bool tracked = shared_last_ ? shared_numbers_.contains(target)
                    : std::ranges::any_of(subscribers_.at(target), [&](ConnId id) { return network_id(id, target).has_value(); });
                if (!tracked) pending_orb_values_.emplace(target, e.orb().experience);
            }
            if (shared_last_) {
                auto [it, added] = shared_numbers_.try_emplace(target);
                if (added) it->second = allocate_shared();
                c.number = it->second;
            } else {
                if (observer.next > INT32_MAX) throw std::overflow_error("entity network IDs exhausted");
                c.number = static_cast<std::int32_t>(observer.next++);
            }
        }
        const auto type = tables_.entity_type(gameplay::entity_type_name(e.kind, gameplay::entity_payload(e))).value();
        if (e.kind == EntityKind::experience_orb) {
            out.send(to, wire_.experience_orb(c.number, display_uuid(e), type, e.position, e.orb().experience));
        } else {
            std::int32_t data = 0;
            if (e.kind == EntityKind::falling_block) {
                if (!falling_blocks_) falling_blocks_.emplace(tables_, mapping_);
                data = falling_blocks_->wire(e.falling().carried);
            }
            out.send(to, wire_.spawn_entity(c.number, display_uuid(e), type, e.position, 0, 0, 0, data, e.velocity));
        }
        observer.visible.emplace(c.number, e.id);
        c.visible = true;
    } else if (e.position != c.position || e.on_ground != c.grounded) {
        out.send(to, wire_.entity_position(c.number, e.position, 0, 0, e.on_ground));
    }
    c.position = e.position;
    c.grounded = e.on_ground;
    if (e.kind == EntityKind::item && (spawn || c.stack != e.item().stack)) {
        const auto& s = e.item().stack;
        const auto item = tables_.item_id(mapping_.item_name(s.item)).value();
        out.send(to, wire_.item_metadata(c.number, {item, s.count, s.damage, s.components}));
        c.stack = s;
    } else if (e.kind == EntityKind::primed_tnt && (spawn || c.value != e.tnt().fuse)) {
        out.send(to, wire_.tnt_metadata(c.number, e.tnt().fuse));
        c.value = e.tnt().fuse;
    } else if (e.kind == EntityKind::experience_orb && wire_.orbs_are_entities() &&
               (spawn ? e.orb().experience != 0 : c.value != e.orb().experience)) {
        out.send(to, wire_.orb_metadata(c.number, e.orb().experience));
        c.value = e.orb().experience;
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
    if (events) events();
    if (observers_.empty()) {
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
            if (watched && candidates.try_emplace(id).second) subscribers_[target].insert(peer);
            if (watched && in_range(observer.camera, e->position)) {
                shown.push_back(&*e);
                continue;
            }
            const auto it = candidates.find(id);
            if (it == candidates.end()) continue;
            auto& c = it->second;
            if (c.visible) {
                removed.push_back(c.number);
                observer.visible.erase(c.number);
                c.visible = false;
            }
            if (!watched) {
                unsubscribe(peer, target);
                candidates.erase(it);
            }
        }
        // Retire old references before announcing new identities. A live
        // candidate leaving distance alone keeps its number for re-entry.
        if (!removed.empty()) out.send(peer, wire_.remove_entities(removed));
        for (const auto* e : shown) display(observer, observer.candidates.at(e->id), *e, out);
    }
}

} // namespace circuit::view
