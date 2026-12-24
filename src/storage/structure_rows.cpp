// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_rows.hpp"

namespace circuit::storage::detail {
namespace {
using contracts::ChunkPos;
using contracts::DimensionId;
using gameplay::LevelDump;
using gameplay::PendingStructureColumn;
constexpr auto overworld = DimensionId::overworld;

bool digest(std::string_view hex) {
    return hex.size() == 64 && hex.find_first_not_of("0123456789abcdef") == hex.npos;
}

std::optional<gameplay::ColumnStructures> predict(ChunkPos) { return {}; }

std::string seal(ChunkPos pos, const gameplay::StructureBirth& value) {
    protocol::Writer w;
    w.i32(pos.x).i32(pos.z).prefixed_bytes(value.index.bytes());
    for (const auto& [p, state] : value.writes)
        w.i32(p.x).i32(p.y).i32(p.z).i32(static_cast<std::int32_t>(state.raw()));
    if (!value.objects.empty()) {
        w.varint(static_cast<std::int32_t>(value.objects.size()));
        for (const auto& [p, device] : value.objects)
            w.i32(p.x).i32(p.y).i32(p.z).u8(static_cast<std::uint8_t>(device.mob))
                .string(device.table,contracts::max_storage_id_bytes).i64(device.seed);
    }
    if (!value.carts.empty()) {
        // Include spawn order and the private roll even though only
        // surviving runtime entities are replayed on a cold restore.
        w.varint(-1).varint(static_cast<std::int32_t>(value.carts.size()));
        for (const auto& [cell, seed] : value.carts)
            w.i32(cell.x).i32(cell.y).i32(cell.z).i64(seed);
    }
    return sha256_hex(w.bytes());
}
} // namespace

bool StructureRows::bind(const Checkpoint& checkpoint, const FlatRows& rows,
                         gameplay::StructureProgram::Handle source) {
    if (!source || rows.kind() != FlatRows::Kind::rows || checkpoint.rules_id != contracts::portal_rules ||
        !checkpoint.state.entity_namespace || source->source_identity().empty() ||
        source->source_identity().size() > (1u << 20)) return false;
    const auto bundle = contracts::BundleRegistry::select_for_replay(checkpoint.bundle_id, checkpoint.rules_id);
    if (!bundle || !source->matches(**bundle, checkpoint.seed, overworld)) return false;
    protocol::Writer encoded;
    encoded.prefixed_bytes(source->source_identity());
    rows.write(encoded);
    const auto signature = sha256_hex(encoded.bytes());
    if (!identity_.empty() && identity_ != signature) return false;
    if (records_.empty()) {
        // split() consumes the chunk list. Keep the immutable start indexes
        // available while each column is checked, including clean neighbours.
        const auto& level = checkpoint.state.level(overworld);
        for (const auto& [pos, initial] : level.pending_structures)
            if (!initial.structures().starts().empty()) origins_.emplace(pos, initial.structures());
        for (const auto& chunk : level.chunks) {
            if (origins_.size() >= PendingStructureColumn::max_columns) break;
            if (!chunk.structures.starts().empty()) origins_.emplace(chunk.pos, chunk.structures);
        }
    }
    identity_ = signature;
    source_ = std::move(source);
    bundle_ = *bundle;
    return true;
}

bool StructureRows::match(const FlatRows& rows, const LevelDump& column, std::size_t count) {
    if (!source_ || attempts_ >= limit || column.dimension != overworld || column.chunks.size() != 1 ||
        !column.chunks.front().structures ||
        !column.turn_offs.empty() || !column.ticks.empty()) return false;
    const auto pos = column.chunks.front().pos;
    ++attempts_;
    const auto fresh = source_->column(pos, predict);
    if (!fresh || !fresh->index || !fresh->adjustments.empty() || !fresh->accepts(*bundle_, overworld, pos) ||
        fresh->index.bytes().size() > max_bytes - bytes_ || fresh->writes.size() > max_cells - cells_ ||
        !rows.fits(count, cells_ + fresh->writes.size()) || !rows.assembled(column, *fresh)) return false;
    // An external reference may have survived its owner's removal or a
    // change of packs. Never infer the identity of a missing source from a
    // matching target alone. Completed neighbours may have extra references,
    // so resolve those through the same saved-piece check as first activation.
    bool recheck{};
    for (const auto& [origin, initial] : fresh->origins) {
        const auto found = origins_.find(origin);
        if (found == origins_.end()) return false;
        recheck |= found->second != initial.structures();
    }
    if (recheck) {
        if (attempts_ >= limit) return false;
        ++attempts_;
        const auto saved = source_->column(pos, [&](ChunkPos origin) -> std::optional<gameplay::ColumnStructures> {
            if (pos == origin) return {};
            const auto it = origins_.find(origin);
            return it == origins_.end() ? gameplay::ColumnStructures{} : it->second;
        });
        if (!saved || saved->index != fresh->index || !saved->origins.empty() ||
            !saved->adjustments.empty() || saved->writes != fresh->writes || saved->objects != fresh->objects ||
            saved->carts != fresh->carts)
            return false;
    }
    if (!records_.emplace(pos, Record{false, seal(pos, *fresh)}).second) return false;
    cells_ += fresh->writes.size();
    bytes_ += fresh->index.bytes().size();
    return true;
}

void StructureRows::reduce(gameplay::PendingStructures& pending) {
    // Only unmodified, fully reproducible starts qualify. In particular a
    // lookup count, nonzero timestamp or different field order is retained.
    if (!source_) return;
    for (auto it = pending.begin(); it != pending.end() && attempts_ < limit; ) {
        const auto& [pos, saved] = *it;
        if (saved.status() == "minecraft:structure_starts" && saved.bytes().size() <= max_bytes - bytes_) {
            ++attempts_;
            const auto fresh = source_->initial(pos);
            if (fresh && *fresh == saved &&
                records_.emplace(pos, Record{true, sha256_hex(saved.bytes())}).second) {
                bytes_ += saved.bytes().size();
                it = pending.erase(it);
                continue;
            }
        }
        ++it;
    }
}

void StructureRows::write(protocol::Writer& w) const {
    w.string(identity_, 64).varint(static_cast<std::int32_t>(records_.size()));
    for (const auto& [pos, record] : records_)
        w.i32(pos.x).i32(pos.z).boolean(record.stage).string(record.digest, 64);
}

Status StructureRows::read(protocol::Reader& r) {
    const auto id = r.string(64);
    const auto count = r.length(limit, 74);
    if (!id || !digest(*id) || !count || !*count) return std::unexpected("invalid structure profile");
    identity_ = *id;
    for (std::size_t n = 0; n < *count; ++n) {
        const auto x = r.i32(), z = r.i32();
        const auto stage = r.boolean();
        auto hash = r.string(64);
        if (!x || !z || !stage || !hash || !digest(*hash)) return std::unexpected("invalid structure record");
        const ChunkPos pos{*x, *z};
        constexpr auto edge = contracts::world_border / 16;
        if (pos.x < -edge || pos.x >= edge || pos.z < -edge || pos.z >= edge ||
            (!records_.empty() && pos <= records_.rbegin()->first))
            return std::unexpected("unordered or invalid structure column");
        records_.emplace_hint(records_.end(), pos, Record{*stage, std::move(*hash)});
    }
    return {};
}

std::expected<StructureCells, std::string> StructureRows::restore(
    const StructureLoader& loader, const FlatRows& rows, Checkpoint& checkpoint,
    std::vector<LevelDump::Chunk>& columns) {
    if (!loader || columns.empty() || !std::ranges::is_sorted(columns, {}, &LevelDump::Chunk::pos))
        return std::unexpected("compact structures require original source and inline columns");
    auto source = loader(checkpoint);
    if (!source) return std::unexpected(source.error());
    if (!bind(checkpoint, rows, std::move(*source)))
        return std::unexpected("changed structure source or flat profile");
    auto& pending = checkpoint.state.level(overworld).pending_structures;
    std::size_t remaining = PendingStructureColumn::max_total;
    for (const auto& [pos, item] : pending) {
        if (item.bytes().size() > remaining) return std::unexpected("pending structure budget exceeded");
        remaining -= item.bytes().size();
    }
    StructureCells writes;
    for (const auto& [pos, record] : records_) {
        if (pending.contains(pos)) return std::unexpected("duplicate unfinished structure column");
        auto it = std::ranges::lower_bound(columns, pos, {}, &LevelDump::Chunk::pos);
        const bool present = it != columns.end() && it->pos == pos;
        if (record.stage) {
            if (present || pending.size() >= PendingStructureColumn::max_columns)
                return std::unexpected("excessive or conflicting unfinished structure column");
            auto saved = source_->initial(pos);
            if (!saved || !saved->accepts(bundle_->protocol, overworld, pos) ||
                saved->status() != "minecraft:structure_starts" || saved->bytes().size() > max_bytes - bytes_ ||
                saved->bytes().size() > remaining || sha256_hex(saved->bytes()) != record.digest)
                return std::unexpected("different regenerated unfinished structure column");
            bytes_ += saved->bytes().size();
            remaining -= saved->bytes().size();
            pending.emplace(pos, std::move(*saved));
        } else {
            if (!present || it->structures) return std::unexpected("missing or duplicate structure owner");
            auto generated = source_->column(pos, predict);
            if (!generated || !generated->index || !generated->adjustments.empty() ||
                !generated->accepts(*bundle_, overworld, pos) ||
                generated->index.bytes().size() > max_bytes - bytes_ ||
                generated->writes.size() > max_cells - cells_ || seal(pos, *generated) != record.digest)
                return std::unexpected("different regenerated structure pieces or cells");
            bytes_ += generated->index.bytes().size();
            cells_ += generated->writes.size();
            if (!rows.fits(columns.size(), cells_)) return std::unexpected("structure cell budget exceeded");
            it->structures = std::move(generated->index);
            writes.emplace(pos, StructureEdits{std::move(generated->writes),std::move(generated->objects)});
        }
    }
    return writes;
}
} // namespace circuit::storage::detail
