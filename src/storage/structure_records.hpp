// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace circuit::storage::structure_records {
using gameplay::ColumnStructures;
using gameplay::PendingStructureColumn;
using contracts::ChunkPos;
using contracts::DimensionId;

// Detached columns carry their own release. Once the complete world is
// available, verify it again against the selected bundle and owner.
template<class T>
inline std::uint16_t release(const T& source, DimensionId dim, ChunkPos pos) {
    if (source.accepts(769, dim, pos)) return 769;
    if (source.accepts(772, dim, pos)) return 772;
    return 0;
}

inline bool valid(const gameplay::LevelDump& level, const Checkpoint* checkpoint, bool& present) {
    const auto& pending = level.pending_structures;
    if ((!checkpoint && !pending.empty()) || pending.size() > PendingStructureColumn::max_columns) return false;
    std::size_t room = PendingStructureColumn::max_total;
    const auto accept = [&](const auto& source, ChunkPos pos) {
        present = true;
        const auto protocol = release(source, level.dimension, pos);
        if (!protocol) return false;
        if (!checkpoint) return true;
        const auto& c = *checkpoint;
        if (c.rules_id != contracts::portal_rules) return false;
        const auto bundle = contracts::BundleRegistry::select_for_replay(c.bundle_id, c.rules_id);
        return bundle && (*bundle)->protocol == protocol;
    };
    for (const auto& [pos, entry] : pending) {
        if (!accept(entry, pos) || entry.bytes().size() > room) return false;
        room -= entry.bytes().size();
    }
    for (const auto& c : level.chunks)
        if ((c.structures && !accept(c.structures, c.pos)) || pending.contains(c.pos)) return false;
    return true;
}

template<class T>
inline void write(protocol::Writer& w, const T& source, DimensionId dim, ChunkPos pos) {
    const auto protocol = release(source, dim, pos);
    if (!protocol || source.bytes().empty()) throw std::invalid_argument("invalid structure owner");
    w.u16(protocol).prefixed_bytes(source.bytes());
}

inline void write_pending(protocol::Writer& w, const gameplay::LevelDump& l) {
    w.varint(static_cast<std::int32_t>(l.pending_structures.size()));
    for (const auto& [pos, entry] : l.pending_structures) {
        w.i32(pos.x).i32(pos.z);
        write(w, entry, l.dimension, pos);
    }
}

template<class T>
inline bool read(protocol::Reader& r, DimensionId dim, ChunkPos pos, T& out, std::size_t remaining) {
    const auto release = r.u16();
    if (!release) return false;
    if constexpr (std::is_same_v<T, ColumnStructures>) {
        if (!*release) return true;
    }
    if (*release != 769 && *release != 772) return false;
    const auto size = r.length(std::min(T::max_bytes, remaining));
    if (!size || !*size) return false;
    const auto bytes = r.raw(*size);
    const auto bundle = contracts::BundleRegistry::select_for_replay(*release == 769 ? "java-1.21.4" : "java-1.21.8",
                                                                     contracts::portal_rules);
    if (!bytes || !bundle) return false;
    auto entry = T::read(**bundle, dim, pos, *bytes);
    if (!entry || entry->bytes().empty()) return false;
    out = std::move(*entry);
    return true;
}

inline bool read_pending(protocol::Reader& r, gameplay::LevelDump& l) {
    auto remaining = PendingStructureColumn::max_total;
    const auto count = r.length(PendingStructureColumn::max_columns, 12);
    if (!count) return false;
    for (std::size_t i = 0; i < *count; ++i) {
        const auto x = r.i32(), z = r.i32();
        if (!x || !z) return false;
        const ChunkPos pos{*x, *z};
        if (!l.pending_structures.empty() && pos <= l.pending_structures.rbegin()->first) return false;
        PendingStructureColumn entry;
        if (!read(r, l.dimension, pos, entry, remaining)) return false;
        remaining -= entry.bytes().size();
        l.pending_structures.emplace_hint(l.pending_structures.end(), pos, std::move(entry));
    }
    return true;
}

} // namespace circuit::storage::structure_records
