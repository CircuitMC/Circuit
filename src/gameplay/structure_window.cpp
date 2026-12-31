// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/structure_window.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace circuit::gameplay {

bool StructureBirth::needs_device(BlockState state) noexcept {
    return has_block_entity(state.type()) || is_passive_spawner(state) || brushable(state);
}

bool StructureDevice::fits(BlockState state) const noexcept {
    using enum contracts::SpawnerMob;
    if (mob != none)
        return (mob == silverfish || mob == cave_spider || mob == blaze) && is_passive_spawner(state) &&
               table.empty() && !seed && host == Host::chest;
    if (!contracts::valid_storage_id(table) || table == DeferredLoot::bonus_name) return false;
    if (host == Host::brushable) return brushable(state);
    return seed && ((host == Host::chest && state.is(BlockType::chest)) ||
                    (host == Host::dispenser && state.is(BlockType::dispenser)));
}

BlockEntity StructureDevice::initial() const {
    BlockEntity box{};
    if (mob != contracts::SpawnerMob::none) {
        box.kind = BlockType::other;
        box.spawner.emplace(mob);
    } else if (host == Host::brushable) {
        box.kind = BlockType::other;
        contracts::Excavation buried{};
        buried.table = table;
        buried.seed = seed;
        box.treasure = contracts::Brushable(std::move(buried));
    } else {
        box.kind = host == Host::dispenser ? BlockType::dispenser : BlockType::chest;
        box.slots.resize(container_size(box.kind));
        box.loot = {DeferredLoot::Table::named,seed,table};
    }
    return box;
}

bool StructureBirth::prepare(const contracts::VersionBundle& bundle, contracts::DimensionId level,
    contracts::ChunkPos pos, const Lookup& existing, const Partial& stage, std::size_t& budget) {
    if (!accepts(bundle, level, pos)) return false;
    for (auto& [key, change] : adjustments) {
        if (!existing || !stage || change.before.bytes().size() > budget) return false;
        budget -= change.before.bytes().size();
        if (existing(key) != change.before) return false;
        change.after = change.before;
        if (!change.heights.empty()) {
            auto shifted = change.before.shift_ships(bundle, change.heights);
            if (!shifted) return false;
            change.after = std::move(*shifted);
        }
        if (!change.igloos.empty()) {
            if (!change.heights.empty()) {
                if (change.after.bytes().size() > budget) return false;
                budget -= change.after.bytes().size();
            }
            auto settled = change.after.settle_igloos(bundle, change.igloos);
            if (!settled) return false;
            change.after = std::move(*settled);
        }
        if (!change.ruins.empty()) {
            if (!change.heights.empty() || !change.igloos.empty()) {
                if (change.after.bytes().size() > budget) return false;
                budget -= change.after.bytes().size();
            }
            auto settled = change.after.settle_ruins(bundle, change.ruins);
            if (!settled) return false;
            change.after = std::move(*settled);
        }
        if (!change.devices.empty()) {
            if (!change.heights.empty() || !change.igloos.empty() || !change.ruins.empty()) {
                if (change.after.bytes().size() > budget) return false;
                budget -= change.after.bytes().size();
            }
            auto placed = change.after.settle_devices(bundle,change.devices,pos);
            if (!placed) return false;
            change.after = std::move(*placed);
        }
        change.pending = {};
        if (const auto* saved = stage(key)) {
            if (saved->bytes().size() > budget || saved->structures() != change.before) return false;
            budget -= saved->bytes().size();
            auto updated = saved->with_index(bundle, change.after);
            if (!updated) return false;
            change.pending = std::move(*updated);
        }
    }
    return true;
}

StructureBirth StructureProgram::settle(const contracts::VersionBundle& bundle, contracts::DimensionId level, ChunkPos pos,
    const PendingStructureColumn* stage, const Existing& existing, const StructureBirth::Partial& partial, const Room& room) const {
    std::string reason;
    const auto admitted = [&](StructureBirth& birth) {
        std::size_t metadata = 64u << 20;
        return birth.prepare(bundle, level, pos, existing, partial, metadata) && room(birth);
    };
    const auto taken = [&](std::expected<StructureBirth, std::string>& plan) {
        if (!plan) {
            if (reason.empty()) reason = std::move(plan.error());
            return false;
        }
        if (admitted(*plan)) return true;
        if (reason.empty()) reason = "no room for the origins of its structures";
        if (stage && !proposal(pos, *stage)) return false;
        // The neighbours keep their records as they are.
        plan->origins.clear();
        plan->adjustments.clear();
        return admitted(*plan);
    };
    const auto told = [&](StructureBirth birth) {
        if (!reason.empty()) skipped(pos, reason);
        return birth;
    };
    if (auto plan = stage ? resume(pos, *stage, existing) : column(pos, existing); taken(plan)) return told(std::move(*plan));
    if (!stage)
        if (auto plan = column_apart(pos, existing); taken(plan)) return told(std::move(*plan));
    if (stage && !proposal(pos, *stage))
        throw std::runtime_error("cannot discard unfinished column: " + reason);
    StructureBirth plain;
    if (stage) plain.index = stage->structures();
    if (!admitted(plain)) throw std::runtime_error(reason);
    return told(std::move(plain));
}

bool StructureWindow::prepare(const contracts::VersionBundle& bundle, contracts::DimensionId level,
    std::span<const ChunkPos> positions, const StructureProgram* source, const PendingStructures& pending,
    std::size_t bytes, const StructureProgram::Existing& complete) {
    columns_.clear();
    if (!source) return std::ranges::none_of(positions, [&](auto p) { return pending.contains(p); });
    if (!complete || pending.size() > PendingStructureColumn::max_columns ||
        bytes > PendingStructureColumn::max_total) return false;

    // Keep a sparse overlay. A new reference can publish an origin which
    // itself becomes a full column later in the same fill.
    std::map<ChunkPos, StructureBirth> planned;
    PendingStructures created;
    // Do not rewrite an earlier plan. Its original index is still the
    // expected input to a later adjustment when the batch is committed.
    std::map<ChunkPos, ColumnStructures> adjusted;
    const auto stage = [&](ChunkPos pos) -> const PendingStructureColumn* {
        if (planned.contains(pos)) return nullptr;
        if (const auto it = created.find(pos); it != created.end()) return &it->second;
        const auto it = pending.find(pos);
        return it == pending.end() ? nullptr : &it->second;
    };
    const StructureProgram::Existing existing = [&](ChunkPos pos) -> std::optional<ColumnStructures> {
        if (const auto it = adjusted.find(pos); it != adjusted.end()) return it->second;
        if (const auto it = planned.find(pos); it != planned.end()) return it->second.index;
        if (const auto* item = stage(pos)) return item->structures();
        return complete(pos);
    };
    std::size_t count = pending.size();
    std::size_t metadata = 64u << 20, cells = 1u << 20;
    for (auto pos : positions) {
        if (complete(pos)) continue;
        if (planned.size() >= 2048 || planned.contains(pos)) return false;
        const auto* saved = stage(pos);
        auto birth = saved ? source->resume(pos, *saved, existing) : source->column(pos, existing);
        if (!birth || !birth->prepare(bundle, level, pos, existing, stage, metadata) || birth->writes.size() > cells ||
            birth->index.bytes().size() > metadata) return false;
        metadata -= birth->index.bytes().size();
        cells -= birth->writes.size();
        if (saved) {
            if ((!birth->index && saved->structures()) || !count || saved->bytes().size() > bytes) return false;
            --count;
            bytes -= saved->bytes().size();
        }
        if (birth->origins.size() > PendingStructureColumn::max_columns - count) return false;
        for (const auto& [key, entry] : birth->origins) {
            const auto size = entry.bytes().size();
            if (existing(key) || size > metadata || size > PendingStructureColumn::max_total - bytes)
                return false;
            ++count;
            bytes += size;
            metadata -= size;
            created.emplace(key, entry);
        }
        for (const auto& [key, change] : birth->adjustments) {
            if (!change.pending.bytes().empty()) created.insert_or_assign(key, change.pending);
            else adjusted.insert_or_assign(key, change.after);
        }
        created.erase(pos);
        planned.emplace(pos, std::move(*birth));
    }
    columns_ = std::move(planned);
    return true;
}
} // namespace circuit::gameplay
