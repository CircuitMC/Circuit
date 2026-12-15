// SPDX-License-Identifier: AGPL-3.0-only
#include "watchers.hpp"
#include <algorithm>
#include <cstdlib>
#include <stdexcept>

namespace circuit::view {
using namespace contracts;
using net::ConnId;

namespace {
constexpr int batch_limit = 32;

bool inside(ChunkPos pos) {
    constexpr auto edge = world_border / 16;
    return pos.x >= -edge && pos.x < edge && pos.z >= -edge && pos.z < edge;
}
} // namespace

ChunkWatchers::ChunkWatchers(const VersionBundle& bundle, std::size_t soft_limit)
    : chunks_(bundle), wire_(bundle.protocol), protocol_(bundle.protocol),
      max_radius_(bundle.limits.max_ticket_radius), soft_limit_(soft_limit) {}

void ChunkWatchers::validate(ChunkKey center, int radius) const {
    if (!valid_dimension(static_cast<std::uint8_t>(center.dimension)) || !inside(center.pos) || radius > max_radius_)
        throw std::invalid_argument("invalid chunk view");
}

bool ChunkWatchers::join(std::shared_ptr<net::Peer> peer, ChunkKey center, std::uint8_t radius, net::Outbox* initial) {
    if (!peer || peer->protocol() != protocol_) return false;
    const auto id = peer->id();
    const auto slot = std::pair{id.reactor, id.slot};
    const auto previous = latest_.find(slot);
    if (previous != latest_.end() && id.generation <= previous->second) return false;
    validate(center, radius);
    if (previous != latest_.end()) leave({id.reactor, id.slot, previous->second});
    latest_[slot] = id.generation;
    if (initial) initial->send(id, wire_.chunk_center(center.pos.x, center.pos.z));
    observers_.emplace(id, Observer{std::move(peer), center, radius, !initial});
    return true;
}

void ChunkWatchers::detach(ConnId id, ChunkKey key) {
    auto column = columns_.find(key);
    column->second.subscribers.erase(id);
    if (column->second.subscribers.empty()) {
        chunks_.forget(key);
        columns_.erase(column);
    }
}

void ChunkWatchers::resend(ConnId id) {
    auto& observer = observers_.at(id);
    for (auto key : observer.known) detach(id, key);
    observer.known.clear();
    observer.pending = observer.recenter = true;
}

void ChunkWatchers::leave(ConnId id) {
    const auto it = observers_.find(id);
    if (it == observers_.end()) return;
    for (auto key : it->second.known) detach(id, key);
    observers_.erase(it);
}

void ChunkWatchers::move(ConnId id, ChunkKey center, std::uint8_t radius) {
    const auto it = observers_.find(id);
    if (it == observers_.end()) return;
    auto& observer = it->second;
    if (center == observer.center && radius == observer.radius) return;
    validate(center, radius);
    if (center.dimension != observer.center.dimension) {
        for (auto key : observer.known) detach(id, key);
        observer.known.clear();
    }
    if (center != observer.center) observer.recenter = true;
    observer.center = center;
    observer.radius = radius;
    observer.pending = true;
}

bool ChunkWatchers::watching(ConnId id, ChunkKey key) const {
    const auto it = columns_.find(key);
    return it != columns_.end() && it->second.generation && it->second.subscribers.contains(id);
}

std::vector<ConnId> ChunkWatchers::watchers(ChunkKey key) const {
    const auto it = columns_.find(key);
    if (it == columns_.end() || !it->second.generation) return {};
    return watchers(key, *it->second.generation);
}

std::vector<ConnId> ChunkWatchers::watchers(ChunkKey key, std::uint32_t generation) const {
    const auto it = columns_.find(key);
    if (it == columns_.end() || it->second.generation != generation) return {};
    const auto& ids = it->second.subscribers;
    return {ids.begin(), ids.end()};
}

void ChunkWatchers::refresh(const runtime::Engine& engine, net::Outbox& out, Changes& changes) {
    for (const auto& update : chunks_.light_updates(engine)) {
        const auto ids = watchers(update.key, update.generation);
        if (!ids.empty()) out.send(ids, out.share(update.bytes));
    }
    for (const auto& [dimension, pos] : engine.changes().chunks) {
        const ChunkKey key{dimension, pos};
        const auto it = columns_.find(key);
        if (it == columns_.end()) continue;
        const auto& column = it->second;
        // A ticket level change can leave the column in the same generation.
        if (column.generation) {
            const auto current = engine.column(key);
            if (current && current->generation == column.generation) continue;
        }
        for (const auto id : column.subscribers) {
            auto& observer = observers_.at(id);
            observer.known.erase(key);
            observer.pending = true;
            if (column.generation) {
                out.send(id, wire_.forget_chunk(pos.x, pos.z));
                changes.forgot.insert(id);
            }
        }
        chunks_.forget(key);
        columns_.erase(it);
    }
}

void ChunkWatchers::prune(ConnId id, Observer& observer, net::Outbox& out, Changes& changes) {
    std::erase_if(observer.known, [&](ChunkKey key) {
        // Keep one extra ring of already sent chunks across small movements.
        const bool sent = columns_.at(key).generation.has_value();
        if (chebyshev_distance(key.pos, observer.center.pos) <= observer.radius + (sent ? 1 : 0)) return false;
        if (sent) {
            out.send(id, wire_.forget_chunk(key.pos.x, key.pos.z));
            changes.forgot.insert(id);
        }
        detach(id, key);
        return true;
    });
}

void ChunkWatchers::send_batch(Observer& observer, const runtime::Engine& engine, net::Outbox& out, Frames& frames,
                                Changes& changes) {
    if (observer.peer->queued_bytes() > soft_limit_) return;
    const auto id = observer.peer->id();
    const auto [dimension, center] = observer.center;
    const int r = observer.radius;
    std::vector<ChunkPos> wanted;
    for (int x = center.x - r; x <= center.x + r; ++x)
        for (int z = center.z - r; z <= center.z + r; ++z)
            if (inside({x, z}) && !observer.known.contains({dimension, {x, z}})) wanted.push_back({x, z});
    // Preserve the first server's traversal and ordering of equal distances.
    std::ranges::sort(wanted, {}, [center](ChunkPos pos) {
        return std::pair{chebyshev_distance(pos, center), std::abs(pos.x - center.x) + std::abs(pos.z - center.z)};
    });

    observer.pending = false;
    int count = 0;
    for (auto pos : wanted) {
        if (count == batch_limit) {
            observer.pending = true;
            break;
        }
        const ChunkKey key{dimension, pos};
        auto [it, fresh] = columns_.try_emplace(key);
        auto& column = it->second;
        if (fresh || column.generation) {
            auto& [frame, entities] = frames[key];
            if (!frame) {
                auto packet = chunks_.chunk(engine, key);
                if (packet) {
                    frame = out.share(packet->bytes);
                    entities = std::move(packet->entities);
                    if (!packet->beacons.empty()) changes.beacons.emplace(key, std::move(packet->beacons));
                    column.generation = packet->generation;
                }
            }
            if (frame) {
                if (!count) out.send(id, wire_.chunk_batch_start());
                out.send(id, frame);
                changes.delivered[key].insert(id);
                if (!entities.empty()) changes.introduced[id].insert(entities.begin(), entities.end());
                ++count;
            }
        }
        column.subscribers.insert(id);
        observer.known.insert(key);
    }
    if (count) out.send(id, wire_.chunk_batch_finished(count));
}

ChunkWatchers::Changes ChunkWatchers::publish(const runtime::Engine& engine, net::Outbox& out) {
    Changes changes;
    for (auto& [id, observer] : observers_) {
        if (!observer.recenter) continue;
        const auto pos = observer.center.pos;
        out.send(id, wire_.chunk_center(pos.x, pos.z));
        observer.recenter = false;
    }
    if (published_ != engine.time()) {
        refresh(engine, out, changes);
        published_ = engine.time();
    }
    for (auto& [id, observer] : observers_)
        if (observer.pending) prune(id, observer, out, changes);
    // Finish all detachments first. Each frame then belongs to exactly
    // one column generation throughout this round, even while paused.
    Frames frames;
    for (auto& [id, observer] : observers_)
        if (observer.pending) send_batch(observer, engine, out, frames, changes);
    return changes;
}

} // namespace circuit::view
