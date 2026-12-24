// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_assembly.hpp"
#include "structure_trial.hpp"
#include "terrain_noise.hpp"
#include <bit>
#include <algorithm>
#include <array>
#include <deque>
#include <tuple>
#include <stdexcept>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using gameplay::LevelRandom;
using gameplay::StructureBox;

void charge(std::size_t& remaining, std::size_t cost) {
    if (cost > remaining) throw std::invalid_argument("excessive jigsaw assembly work");
    remaining -= cost;
}

template <typename T> void shuffle(T& values, LevelRandom& random) {
    for (auto n = values.size(); n > 1; --n) {
        const auto pick = static_cast<std::size_t>(random.next_int(static_cast<std::int32_t>(n)));
        std::swap(values[pick], values[n - 1]);
    }
}

auto connectors(const Entry& entry, LevelRandom& random, std::size_t& remaining) {
    const auto joins = entry.geometry->connectors();
    charge(remaining, 1 + joins.size());
    std::vector<const TemplateConnector*> order;
    order.reserve(joins.size());
    for (const auto& socket : joins) order.push_back(&socket);
    shuffle(order, random);
    std::stable_sort(order.begin(), order.end(), [](const auto* a, const auto* b) {
        return a->selection > b->selection;
    });
    return order;
}

BlockPos rotate(BlockPos offset, TemplateRotation turn) {
    switch (turn) {
    case TemplateRotation::none: return offset;
    case TemplateRotation::clockwise_90: return {-offset.z, offset.y, offset.x};
    case TemplateRotation::clockwise_180: return {-offset.x, offset.y, -offset.z};
    case TemplateRotation::counterclockwise_90: return {offset.z, offset.y, -offset.x};
    }
    throw std::logic_error("invalid jigsaw rotation");
}

BlockPos add(BlockPos a, BlockPos b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
BlockPos subtract(BlockPos a, BlockPos b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }

std::optional<Piece> make(const VersionBundle& version, DimensionId level, const Entry& entry,
                          TemplateRotation turn, BlockPos origin) {
    const auto end = entry.geometry->far_corner(version, level, origin, turn, TemplateMirror::none);
    if (!end) return {};
    const StructureBox box{{std::min(origin.x, end->x), origin.y, std::min(origin.z, end->z)},
                           {std::max(origin.x, end->x), end->y, std::max(origin.z, end->z)}};
    return Piece{&entry, turn, origin, box, {}};
}

bool overlap(const StructureBox& a, const StructureBox& b) {
    return a.low.x <= b.high.x && b.low.x <= a.high.x &&
           a.low.y <= b.high.y && b.low.y <= a.high.y &&
           a.low.z <= b.high.z && b.low.z <= a.high.z;
}

void include(StructureBox& a, const StructureBox& b) {
    a.low = {std::min(a.low.x, b.low.x), std::min(a.low.y, b.low.y), std::min(a.low.z, b.low.z)};
    a.high = {std::max(a.high.x, b.high.x), std::max(a.high.y, b.high.y), std::max(a.high.z, b.high.z)};
}

void append(const Pool& pool, std::vector<const Entry*>& deck, LevelRandom& random, std::size_t& remaining) {
    const auto first = deck.size();
    charge(remaining, static_cast<std::size_t>(pool.total));
    deck.reserve(first + static_cast<std::size_t>(pool.total));
    for (const auto& entry : pool.entries)
        deck.insert(deck.end(), static_cast<std::size_t>(entry.weight), &entry);
    auto tail = std::span(deck).subspan(first);
    shuffle(tail, random);
}

using Aliases = std::map<std::string_view, std::string_view>;
Aliases select(const TrialSettings& profile, BlockPos anchor, std::uint64_t seed, std::size_t& remaining) {
    LevelRandom source(std::bit_cast<std::int64_t>(seed));
    const auto key = terrain_position_seed(anchor.x, anchor.y, anchor.z);
    LevelRandom stream(std::bit_cast<std::int64_t>(std::bit_cast<std::uint64_t>(source.next_long()) ^ key));
    Aliases result;
    for (const auto& binding : profile.bindings) {
        auto ticket = binding.total ? stream.next_int(binding.total) : 0;
        for (const auto& choice : binding.choices) {
            charge(remaining, 1);
            ticket -= choice.weight;
            if (ticket >= 0) continue;
            charge(remaining, choice.targets.size());
            for (const auto& [name, target] : choice.targets)
                if (!result.emplace(name, target).second) throw std::invalid_argument("ambiguous pool alias");
            break;
        }
        if (ticket >= 0) throw std::invalid_argument("invalid alias draw");
    }
    return result;
}

constexpr std::size_t exterior = gameplay::ColumnStructures::max_pieces;
struct Frontier {
    std::size_t index;
    unsigned depth;
    std::size_t volume{exterior};
};

class Builder {
    const VersionBundle& version_;
    const Catalog& catalog_;
    LevelRandom& random_;
    std::size_t& remaining_;
    Assembly assembled_;
    StructureBox space_;
    // A child that connects inside its parent competes for space only
    // with other pieces placed in that same interior.
    bool subspaces_{};
    bool expansion_{};
    int margin_{};
    const SocketSurface& surface_;
    Aliases aliases_;
    using Bucket = std::tuple<std::size_t, int, int, int>;
    std::map<Bucket, std::vector<std::size_t>> buckets_;

    // Index by independent interior and by eight-block cells. Failed
    // candidates usually touch just one occupied cell in a large layout.
    template<class Visit>
    bool cells(const StructureBox& b, std::size_t volume, Visit visit) {
        for (int x = b.low.x >> 3; x <= b.high.x >> 3; ++x)
        for (int z = b.low.z >> 3; z <= b.high.z >> 3; ++z)
        for (int y = b.low.y >> 3; y <= b.high.y >> 3; ++y) {
            charge(remaining_, 1);
            if (!visit(Bucket{volume,x,y,z})) return false;
        }
        return true;
    }

    void reserve(const StructureBox& b, std::size_t volume) {
        if (!subspaces_) return;
        cells(b, volume, [&](const auto& key) {
            buckets_[key].push_back(assembled_.pieces.size());
            return true;
        });
    }
    // The oldest frontier advances first within each placement priority.
    std::map<int, std::deque<Frontier>, std::greater<>> queue_;

    bool accept(const StructureBox& box, std::size_t volume) {
        const auto& bounds = volume == exterior ? space_ : assembled_.pieces.at(volume).box;
        if (!bounds.contains(box.low) || !bounds.contains(box.high)) return false;
        if (!subspaces_) {
            charge(remaining_, assembled_.pieces.size());
            return std::ranges::none_of(assembled_.pieces, [&](const Piece& old) { return overlap(old.box, box); });
        }
        return cells(box, volume, [&](const auto& key) {
            const auto it = buckets_.find(key);
            if (it == buckets_.end()) return true;
            for (const auto index : it->second) {
                charge(remaining_, 1);
                if (overlap(assembled_.pieces[index].box, box)) return false;
            }
            return true;
        });
    }

    // A short piece may need headroom for an upward-facing interior
    // socket. Reserve the tallest offered payload, including the fallback,
    // before collision checks. This is a geometric query with no draws.
    bool expand(Piece& child) {
        if (!expansion_ || child.element->geometry->size.y > 16) return true;
        int height{};
        const auto measure = [&](const Pool& pool) {
            charge(remaining_, pool.entries.size());
            for (const auto& candidate : pool.entries)
                if (candidate.geometry) height = std::max(height, candidate.geometry->size.y);
        };
        for (const auto& socket : child.element->geometry->connectors()) {
            charge(remaining_, 1);
            if (socket.pool == "minecraft:empty") continue;
            constexpr BlockPos steps[]{{1,0,0}, {0,0,1}, {-1,0,0}, {0,0,-1}, {0,1,0}, {0,-1,0}};
            const auto face = socket.front(child.rotation);
            if (face >= std::size(steps)) throw std::invalid_argument("invalid internal connector");
            const auto next = add(rotate(socket.offset, child.rotation), steps[face]);
            if (!child.box.contains(add(child.origin, next))) continue;
            const auto it = catalog_.pools.find(socket.pool);
            if (it == catalog_.pools.end()) throw std::invalid_argument("unresolved internal pool");
            measure(*it->second);
            if (it->second->fallback != "minecraft:empty") measure(*catalog_.pools.at(it->second->fallback));
        }
        if (height) child.box.high.y = std::max(child.box.high.y, child.box.low.y + height + 1);
        return version_.shape(catalog_.level).contains_y(child.box.high.y);
    }

    void connect(const Frontier& task, const TemplateConnector& from) {
        std::string_view key = from.pool;
        if (const auto it = aliases_.find(key); it != aliases_.end()) key = it->second;
        if (key == "minecraft:empty") return;
        const auto source = catalog_.pools.find(key);
        if (source == catalog_.pools.end()) throw std::invalid_argument("unresolved pool alias");
        const auto& pool = *source->second;
        auto& parent = assembled_.pieces[task.index];
        const auto pos = add(parent.origin, rotate(from.offset, parent.rotation));
        constexpr BlockPos offsets[]{{1,0,0}, {0,0,1}, {-1,0,0}, {0,0,-1}, {0,1,0}, {0,-1,0}};
        const auto face = from.front(parent.rotation);
        if (face >= std::size(offsets)) throw std::invalid_argument("invalid connector direction");
        const auto contact = add(pos, offsets[face]);
        const bool source_slope = parent.element->follows_surface;
        std::optional<int> sampled;
        const auto volume = parent.box.contains(contact) ? task.index : task.volume;
        if (!subspaces_ && volume != exterior)
            throw std::invalid_argument("internal jigsaw connectors need a separate placement volume");

        // Retain duplicate weights. The fallback shuffles separately,
        // and is the only deck still available at the depth limit.
        std::vector<const Entry*> deck;
        if (task.depth) append(pool, deck, random_, remaining_);
        if (pool.fallback != "minecraft:empty")
            append(*catalog_.pools.at(pool.fallback), deck, random_, remaining_);
        for (const Entry* entry : deck) {
            if (!entry->geometry) return;
            constexpr auto none = TemplateRotation::none;
            std::array turns{none, TemplateRotation::clockwise_90, TemplateRotation::clockwise_180,
                             TemplateRotation::counterclockwise_90};
            shuffle(turns, random_);
            for (const auto turn : turns) for (const auto* to : connectors(*entry, random_, remaining_)) {
                if (!from.accepts(parent.rotation, *to, turn)) continue;
                auto origin = subtract(contact, rotate(to->offset, turn));
                // delta_y records the socket steps, even when a road
                // follows a hill and the resulting boxes differ in Y.
                const int delta = origin.y - parent.origin.y;
                const bool target_slope = entry->follows_surface;
                if (source_slope || target_slope) {
                    if (!surface_) throw std::invalid_argument("missing projected jigsaw survey");
                    if (!sampled) {
                        charge(remaining_, 1);
                        sampled = surface_(pos.x, pos.z);
                        const auto shape = version_.shape(catalog_.level);
                        if (*sampled < shape.min_y || *sampled > shape.min_y + shape.height)
                            throw std::invalid_argument("invalid projected jigsaw height");
                    }
                    origin.y = *sampled - to->offset.y;
                }
                auto child = make(version_, catalog_.level, *entry, turn, origin);
                if (!child || !expand(*child) || !accept(child->box, volume)) continue;
                if (assembled_.pieces.size() >= gameplay::ColumnStructures::max_pieces)
                    throw std::invalid_argument("excessive jigsaw pieces");
                child->ground_level_delta = target_slope ? 1 : parent.ground_level_delta - delta;
                const int plane = source_slope ? *sampled + (target_slope ? delta / 2 : 0) : pos.y;
                const int old_ground = plane - from.offset.y + parent.ground_level_delta;
                const int new_ground = plane - to->offset.y + child->ground_level_delta;
                parent.junctions.push_back({contact, delta, old_ground - assembled_.ground, target_slope});
                child->junctions.push_back({pos, -delta, new_ground - assembled_.ground, source_slope});
                include(assembled_.bounds, child->box);
                if (task.depth > 1 || (task.depth && subspaces_))
                    queue_[from.placement].push_back({assembled_.pieces.size(), task.depth - 1, volume});
                reserve(child->box, volume);
                assembled_.pieces.push_back(std::move(*child));
                return;
            }
        }
    }

public:
    Builder(const VersionBundle& version, const Catalog& catalog, LevelRandom& random, std::size_t& remaining,
            const Root& root, Piece first, std::uint64_t seed, const SocketSurface& surface)
        : version_(version), catalog_(catalog), random_(random), remaining_(remaining),
          assembled_{{}, first.box, first.origin.y + 1}, subspaces_(root.settlement.has_value()),
          expansion_(root.settlement && root.settlement->expansion), margin_(root.margin()), surface_(surface) {
        const auto& box = first.box;
        // An even width has two middle columns, and the lower one counts. This
        // decides whether a piece at the limit still fits. Recorded cities do
        // not tell truncation from flooring at negative coordinates.
        const BlockPos center{(box.low.x + box.high.x) / 2, assembled_.ground, (box.low.z + box.high.z) / 2};
        const auto n = root.max_distance;
        const BlockPos extent{n,n,n};
        space_ = {subtract(center, extent), add(center, extent)};
        if (root.trial) {
            const auto& trial = *root.trial;
            subspaces_ = true;
            space_.low.y = std::max(space_.low.y, trial.shape.min_y + trial.padding);
            space_.high.y = std::min(space_.high.y, trial.shape.min_y + trial.shape.height - trial.padding - 1);
            aliases_ = select(trial, {first.origin.x, assembled_.ground, first.origin.z}, seed, remaining_);
        }
        reserve(first.box, exterior);
        assembled_.pieces.push_back(std::move(first));
        if (root.depth) queue_[0].push_back({0, root.depth});
    }

    Assembly finish(ChunkPos pos) {
        while (!queue_.empty()) {
            auto it = queue_.begin();
            const auto task = it->second.front();
            it->second.pop_front();
            if (it->second.empty()) queue_.erase(it);
            const auto& entry = *assembled_.pieces[task.index].element;
            for (const auto* join : connectors(entry, random_, remaining_)) connect(task, *join);
        }
        for (const auto corner : {assembled_.bounds.low, assembled_.bounds.high}) {
            const auto c = chunk_of(corner);
            if (std::max(std::abs(c.x - pos.x), std::abs(c.z - pos.z)) > gameplay::ColumnStructures::radius)
                throw std::invalid_argument("jigsaw exceeds the column reference radius");
        }
        assembled_.bounds.low.x -= margin_;
        assembled_.bounds.low.z -= margin_;
        assembled_.bounds.high.x += margin_;
        assembled_.bounds.high.z += margin_;
        return std::move(assembled_);
    }
};
} // namespace

std::optional<Assembly> assemble(const VersionBundle& version, const Catalog& catalog, const Root& root,
                                 ChunkPos pos, LevelRandom& random, std::size_t& remaining, const Site& site,
                                 std::uint64_t seed, const SocketSurface& surface) {
    if (!root.depth && !root.target) return {}; // a jigsaw block without levels places its first piece
    const auto turn = static_cast<TemplateRotation>(random.next_int(4));
    auto draw = random.next_int(root.pool->total);
    for (const auto& entry : root.pool->entries) {
        charge(remaining, 1);
        draw -= entry.weight;
        if (draw >= 0) continue;
        if (!entry.geometry) return {};
        auto origin = chunk_origin(pos, root.height);
        BlockPos pivot{};
        if (!root.target && root.settlement && !root.settlement->anchor.empty()) {
            const auto choices = connectors(entry,random,remaining);
            const auto chosen = std::ranges::find_if(choices,[&](const auto* socket) {
                return socket->name == root.settlement->anchor;
            });
            if (chosen == choices.end()) return {};
            pivot = rotate((*chosen)->offset,turn);
            origin = subtract(origin,pivot);
        }
        if (root.target) {
            const auto choices = connectors(entry,random,remaining);
            const auto chosen = std::ranges::find(choices, root.target->name, [](const auto* socket) { return socket->name; });
            if (chosen == choices.end()) return {};
            origin = subtract(root.target->pos, rotate((*chosen)->offset,turn));
        }
        if (site) {
            const auto size = entry.geometry->size;
            const auto far = add(origin, rotate({size.x - 1, 0, size.z - 1}, turn));
            // Java signed division truncates toward zero even west or north
            // of the origin. An even-sized rotated piece can cross a biome.
            const auto y = site((origin.x + far.x) / 2, (origin.z + far.z) / 2);
            if (!y) return {};
            origin.y = *y - pivot.y;
            if (!version.shape(catalog.level).contains_y(origin.y) ||
                !version.shape(catalog.level).contains_y(origin.y + size.y - 1)) {
                if (root.trial) return {};
                throw std::invalid_argument("projected structure root outside dimension");
            }
        }
        auto first = make(version, catalog.level, entry, turn, origin);
        if (!first) return {};
        if (root.trial) {
            const auto& trial = *root.trial;
            if (first->box.low.y < trial.shape.min_y + trial.padding ||
                first->box.high.y >= trial.shape.min_y + trial.shape.height - trial.padding) return {};
        }
        return Builder(version, catalog, random, remaining, root, std::move(*first), seed, surface).finish(pos);
    }
    throw std::logic_error("corrupt structure pool weights");
}
} // namespace circuit::server::jigsaw
