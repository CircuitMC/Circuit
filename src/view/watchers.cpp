// SPDX-License-Identifier: AGPL-3.0-only
#include "watchers.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <stdexcept>
#include <utility>

namespace circuit::view {
using namespace contracts;
using net::ConnId;

namespace {
constexpr int batch_limit = 32;

bool inside(ChunkPos pos) {
    constexpr auto edge = world_border / 16;
    return pos.x >= -edge && pos.x < edge && pos.z >= -edge && pos.z < edge;
}

// The same footprint controls both delivery and retirement. The private
// zero- and one-column radii retain the old square and its sent margin.
bool in_view(ChunkPos delta, int radius, ChunkProjection projection, bool sent = false) {
    const int x = std::abs(delta.x), z = std::abs(delta.z);
    if (radius < 2 || projection == ChunkProjection::first_generation)
        return std::max(x, z) <= radius + (sent ? 1 : 0);
    // Bound the operands before squaring, even on a world-spanning move.
    if (std::max(x, z) > radius + 1) return false;
    const int dx = std::max(0, x - 2), dz = std::max(0, z - 2);
    return dx * dx + dz * dz < radius * radius;
}

// Clients work out the light of a change themselves, except where they lack
// a column next to it. Official servers tell them of those columns only
// (tools/probe/topics/seen/margin).
bool at_margin(ChunkPos delta, int radius, ChunkProjection projection) {
    for (int x = -1; x <= 1; ++x)
        for (int z = -1; z <= 1; ++z)
            if (!in_view({delta.x + x, delta.z + z}, radius, projection)) return true;
    return false;
}
} // namespace

const std::vector<ChunkPos>& ChunkWatchers::offsets_for(const Observer& observer) {
    const bool original = projection_ == ChunkProjection::first_generation;
    const auto radius = observer.radius;
    auto& offsets = offsets_[radius];
    if (!original && !offsets.empty()) return offsets;

    // The first server sorted only the remaining columns each round.
    // Filtering after the sort changes the order of equal-distance ties.
    const auto [dimension, center] = observer.center;
    const int bound = original ? radius : radius + 1;
    offsets.clear();
    offsets.reserve((2 * bound + 1) * (2 * bound + 1));
    for (int x = -bound; x <= bound; ++x) {
        for (int z = -bound; z <= bound; ++z) {
            if (original) {
                const ChunkPos pos{center.x + x, center.z + z};
                if (!inside(pos) || observer.known.contains({dimension, pos})) continue;
            } else if (!in_view({x, z}, radius, projection_)) continue;
            offsets.push_back({x, z});
        }
    }
    std::ranges::sort(offsets, {}, [](ChunkPos pos) {
        return std::pair{chebyshev_distance(pos, {}), std::abs(pos.x) + std::abs(pos.z)};
    });
    return offsets;
}

ChunkWatchers::ChunkWatchers(const VersionBundle& bundle, std::size_t soft_limit,
                             const std::vector<server::RegistryEntries>* standard, ChunkProjection projection,
                             std::string_view flat_biome, bool void_preset, gameplay::BiomeField::Handle biomes, bool stored_biomes)
    : chunks_(bundle, standard, flat_biome, void_preset, std::move(biomes), stored_biomes,
              projection == ChunkProjection::current),
      wire_(bundle.protocol), protocol_(bundle.protocol), projection_(projection),
      offsets_(bundle.limits.max_ticket_radius + 1), soft_limit_(soft_limit) {
    if (projection_ == ChunkProjection::first_generation && !supports(net::RegistryLayout::minimal))
        throw std::invalid_argument("view: first-generation projection requires a plains world");
}

void ChunkWatchers::validate(ChunkKey center, std::size_t radius) const {
    if (!valid_dimension(static_cast<std::uint8_t>(center.dimension)) || !inside(center.pos) || radius >= offsets_.size())
        throw std::invalid_argument("invalid chunk view");
}

bool ChunkWatchers::join(std::shared_ptr<net::Peer> peer, ChunkKey center, std::uint8_t radius, net::Outbox* initial,
                         net::RegistryLayout layout) {
    if (!peer || peer->protocol() != protocol_ || !supports(layout)) return false;
    const auto id = peer->id();
    const auto slot = std::pair{id.reactor, id.slot};
    const auto previous = latest_.find(slot);
    if (previous != latest_.end() && id.generation <= previous->second) return false;
    validate(center, radius);
    if (previous != latest_.end()) leave({id.reactor, id.slot, previous->second});
    latest_[slot] = id.generation;
    if (initial) initial->send(id, wire_.chunk_center(center.pos.x, center.pos.z));
    // The minimal biome table preserves the first server's plains ID.
    if (projection_ == ChunkProjection::first_generation) layout = net::RegistryLayout::minimal;
    observers_.emplace(id, Observer{std::move(peer), center, radius, layout, !initial});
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
    observer.recenter = true;
    observer.next = 0;
}

void ChunkWatchers::resend(ConnId id, ChunkKey key) {
    auto& observer = observers_.at(id);
    if (!observer.known.erase(key)) return;
    detach(id, key);
    observer.next = 0;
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
    observer.trim = true;
    observer.next = 0;
}

void ChunkWatchers::send_biomes(const runtime::Engine& engine, ChunkKey key, net::Outbox& out) const {
    auto viewers = watchers(key);
    std::erase_if(viewers, [&](ConnId id) { return !standard_registry(id); });
    if (viewers.empty()) return;
    if (auto packet = chunks_.biome_update(engine, key)) out.send(viewers, out.share(std::move(*packet)));
}

bool ChunkWatchers::watching(ConnId id, ChunkKey key) const {
    const auto it = columns_.find(key);
    return it != columns_.end() && it->second.generation && it->second.subscribers.contains(id);
}

const std::set<ConnId>& ChunkWatchers::audience(ChunkKey key) const {
    static const std::set<ConnId> empty;
    const auto it = columns_.find(key);
    return it == columns_.end() || !it->second.generation ? empty : it->second.subscribers;
}

std::vector<ConnId> ChunkWatchers::watchers(ChunkKey key) const {
    const auto& ids = audience(key);
    return {ids.begin(), ids.end()};
}

std::vector<ConnId> ChunkWatchers::watchers(ChunkKey key, std::uint32_t generation) const {
    const auto it = columns_.find(key);
    if (it == columns_.end() || it->second.generation != generation) return {};
    const auto& ids = it->second.subscribers;
    return {ids.begin(), ids.end()};
}

void ChunkWatchers::refresh(const runtime::Engine& engine, net::Outbox& out, Changes& changes) {
    for (const auto& update : chunks_.light_updates(engine)) {
        auto ids = watchers(update.key, update.generation);
        if (projection_ == ChunkProjection::current && !update.repairs_light)
            std::erase_if(ids, [&](ConnId id) {
                const auto& observer = observers_.at(id);
                const auto center = observer.center.pos, pos = update.key.pos;
                return !at_margin({pos.x - center.x, pos.z - center.z}, observer.radius, projection_);
            });
        if (!ids.empty()) out.send(ids, out.share(update.bytes));
    }
    for (const auto& [dimension, pos] : engine.changes().chunks) {
        const ChunkKey key{dimension, pos};
        const auto it = columns_.find(key);
        if (it == columns_.end()) continue;
        const auto& column = it->second;
        // A ticket level change can leave the column in the same generation.
        if (column.generation && engine.generation(key) == column.generation) continue;
        for (const auto id : column.subscribers) {
            auto& observer = observers_.at(id);
            observer.known.erase(key);
            observer.next = 0;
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
        const auto center = observer.center.pos;
        const bool sent = columns_.at(key).generation.has_value();
        if (in_view({key.pos.x - center.x, key.pos.z - center.z}, observer.radius, projection_, sent)) return false;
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
    const auto& offsets = offsets_for(observer);
    auto next = *observer.next;
    int count = 0, limit = batch_limit;
    if (paced_) {
        if (observer.waiting >= observer.allowed) return;
        observer.quota = std::min(observer.quota + observer.rate, std::max(1.f, observer.rate));
        if (observer.quota < 1) return;
        limit = static_cast<int>(observer.quota);
    }
    while (next < offsets.size() && count < limit) {
        const auto delta = offsets[next++];
        const ChunkPos pos{center.x + delta.x, center.z + delta.z};
        const ChunkKey key{dimension, pos};
        if (!inside(pos) || !observer.known.insert(key).second) continue;
        auto [it, fresh] = columns_.try_emplace(key);
        auto& column = it->second;
        if (fresh || column.generation) {
            auto [delivery, first] = frames.try_emplace(key);
            auto& [variants, entities] = delivery->second;
            auto& frame = variants.at(std::to_underlying(observer.layout));
            if (!frame) {
                if (auto packet = chunks_.chunk(engine, key, observer.layout)) {
                    frame = out.share(packet->bytes);
                    if (first) {
                        entities = std::move(packet->entities);
                        if (!packet->beacons.empty()) changes.beacons.emplace(key, std::move(packet->beacons));
                        column.generation = packet->generation;
                    }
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
    }
    if (next == offsets.size()) observer.next.reset();
    else observer.next = projection_ == ChunkProjection::first_generation ? 0 : next;
    if (!count) return;
    out.send(id, wire_.chunk_batch_finished(count));
    observer.quota -= static_cast<float>(count);
    ++observer.waiting;
}

void ChunkWatchers::received(ConnId id, float chunks) {
    const auto it = observers_.find(id);
    if (it == observers_.end()) return;
    auto& observer = it->second;
    observer.allowed = 10;
    observer.rate = std::isnan(chunks) ? 0.f : std::clamp(chunks, 0.f, 64.f);
    if (observer.waiting) --observer.waiting;
    if (!observer.waiting) observer.quota = std::max(observer.quota, 1.f);
}

void ChunkWatchers::send_center(net::ConnId id, net::Outbox& out) {
    auto& observer = observers_.at(id);
    if (!observer.recenter) return;
    const auto pos = observer.center.pos;
    out.send(id, wire_.chunk_center(pos.x, pos.z));
    observer.recenter = false;
}

ChunkWatchers::Changes ChunkWatchers::publish(const runtime::Engine& engine, net::Outbox& out) {
    Changes changes;
    for (const auto& [id, observer] : observers_)
        if (observer.recenter) send_center(id, out);
    if (published_ != engine.time()) {
        refresh(engine, out, changes);
        published_ = engine.time();
    }
    for (auto& [id, observer] : observers_)
        if (std::exchange(observer.trim, false)) prune(id, observer, out, changes);
    // Finish all detachments first. Each frame then belongs to exactly
    // one column generation throughout this round, even while paused.
    Frames frames;
    for (auto& [id, observer] : observers_)
        if (observer.next) send_batch(observer, engine, out, frames, changes);
    return changes;
}

} // namespace circuit::view
