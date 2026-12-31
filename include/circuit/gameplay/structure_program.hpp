// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/biome_population.hpp>
#include <circuit/contracts/animal.hpp>
#include <circuit/gameplay/block.hpp>
#include <circuit/gameplay/structure_layout.hpp>
#include <circuit/gameplay/structures.hpp>
#include <array>
#include <functional>
#include <optional>
#include <string_view>

namespace circuit::gameplay {
class Terrain;
struct BlockEntity;
class RuleContext;

// A slot in a new mineshaft is a birth instruction. Persistent vehicles
// (and their absence after removal) are owned by the entity store.
struct StructureCart {
    contracts::BlockPos cell{};
    std::int64_t seed{};
    bool operator==(const StructureCart&) const = default;
};

// A late pass over an authored flat column can install sealed loot and
// single-species cages. No mutable inventory or clock enters the plan.
struct StructureDevice {
    std::string table{};
    std::int64_t seed{};
    contracts::SpawnerMob mob{};
    enum class Host : std::uint8_t { chest, dispenser, brushable };
    Host host{};
    [[nodiscard]] bool fits(BlockState state) const noexcept;
    [[nodiscard]] BlockEntity initial() const;
    bool operator==(const StructureDevice&) const = default;
};

// A structure pass supplies the starts and neighbour references of one
// fresh column together with just the final writes inside its bounds.
// Saved cells and their block entities never receive the pass again.
struct StructureBirth {
    ColumnStructures index;
    std::map<contracts::BlockPos, BlockState> writes;
    // A freshly generated edge can refer to a neighbouring start without
    // loading its blocks. Publish these origins with the referencing column.
    PendingStructures origins;

    // The last generated slice owns the height in the origin's piece NBT.
    // Only a previously matched start may change. Preflight binds both
    // results to the exact current column before any cells become visible.
    struct Adjustment {
        ColumnStructures before;
        std::map<std::string, std::int32_t> heights;
        ColumnStructures after;
        PendingStructureColumn pending;
        ColumnStructures::IglooHeights igloos{};
        ColumnStructures::RuinHeights ruins{};
        ColumnStructures::Devices devices{};
    };
    std::map<contracts::ChunkPos, Adjustment> adjustments{};
    std::map<contracts::BlockPos, StructureDevice> objects{};
    std::vector<StructureCart> carts{};
    std::vector<contracts::BlockPos> elders{};
    void install_residents(RuleContext&) const;
    [[nodiscard]] static bool needs_device(BlockState) noexcept;
    using Lookup = std::function<std::optional<ColumnStructures>(contracts::ChunkPos)>;
    using Partial = std::function<const PendingStructureColumn*(contracts::ChunkPos)>;
    [[nodiscard]] bool prepare(const contracts::VersionBundle&, contracts::DimensionId, contracts::ChunkPos,
                               const Lookup&, const Partial&, std::size_t& byte_budget);

    // Charge the post-transition limits. The caller checks for conflicts
    // with full columns and owns the current byte total for this level.
    [[nodiscard]] std::optional<std::size_t> pending_size(
        contracts::ChunkPos pos, const PendingStructures& prior, std::size_t bytes) const noexcept {
        const auto current = prior.find(pos);
        const auto count = prior.size() - (current != prior.end());
        if (count > PendingStructureColumn::max_columns ||
            origins.size() > PendingStructureColumn::max_columns - count ||
            bytes > PendingStructureColumn::max_total) return {};
        if (current != prior.end()) {
            if ((!index && current->second.structures()) || current->second.bytes().size() > bytes) return {};
            bytes -= current->second.bytes().size();
        }
        for (const auto& [key, entry] : origins) {
            if (prior.contains(key) || entry.bytes().size() > PendingStructureColumn::max_total - bytes) return {};
            bytes += entry.bytes().size();
        }
        return bytes;
    }

    [[nodiscard]] bool accepts(const contracts::VersionBundle& bundle, contracts::DimensionId level,
                               contracts::ChunkPos pos) const noexcept {
        if (!index) return writes.empty() && origins.empty() && adjustments.empty() && objects.empty() && carts.empty() && elders.empty();
        if (!index.accepts(bundle.protocol, level, pos) || (index.references().empty() && !writes.empty()))
            return false;
        if (!origins.empty()) {
            constexpr auto radius = ColumnStructures::radius;
            constexpr auto width = radius * 2 + 1;
            if (origins.size() >= width * width) return false;
            std::array<bool, width * width> referenced{};
            const auto cell = [&](contracts::ChunkPos source) {
                const auto x = static_cast<std::int64_t>(source.x) - pos.x + radius;
                const auto z = static_cast<std::int64_t>(source.z) - pos.z + radius;
                if (x < 0 || z < 0 || x >= width || z >= width) return referenced.size();
                return static_cast<std::size_t>(z * width + x);
            };
            for (const auto& ref : index.references()) for (auto origin : ref.origins) {
                if (const auto it = origins.find(origin); it != origins.end()) {
                    const auto* start = it->second.structures().start(ref.id);
                    if (!start || !start->valid() || cell(origin) >= referenced.size()) return false;
                    referenced[cell(origin)] = true;
                }
            }
            for (const auto& [key, entry] : origins)
                if (key == pos || !entry.accepts(bundle.protocol, level, key) ||
                    entry.status() != "minecraft:structure_starts" || cell(key) >= referenced.size() ||
                    !referenced[cell(key)]) return false;
        }
        if (!adjustments.empty()) {
            constexpr auto width = ColumnStructures::radius * 2 + 1;
            if (adjustments.size() >= width * width) return false;
            for (const auto& [key, change] : adjustments) {
                const auto count = change.heights.size() + change.igloos.size() + change.ruins.size() + change.devices.size();
                if (key == pos || origins.contains(key) || !count || count > ColumnStructures::max_keys ||
                    !change.before.accepts(bundle.protocol, level, key)) return false;
                std::size_t matched{};
                for (const auto& ref : index.references()) {
                    if (!change.heights.contains(ref.id) && !change.igloos.contains(ref.id) &&
                        !change.ruins.contains(ref.id) && !change.devices.contains(ref.id)) continue;
                    for (auto source : ref.origins) if (source == key) ++matched;
                }
                if (matched != count) return false;
                for (const auto& [id, indices] : change.devices) {
                    const auto* start = change.before.start(id);
                    if (!start || indices.empty() || indices.size() > start->pieces.size()) return false;
                    std::size_t next{};
                    for (const auto i : indices) {
                        if (i < next || i >= start->pieces.size()) return false;
                        const auto point = start->pieces[i].fortress_device();
                        if (!point || contracts::chunk_of(*point) != pos) return false;
                        next = i+1;
                    }
                }
                const auto valid = [&](const auto& pieces, std::size_t limit, std::string_view type) {
                    for (const auto& [id, heights] : pieces) {
                        const auto* start = change.before.start(id);
                        if (!start || heights.empty() || heights.size() > limit ||
                            start->pieces.size() != heights.size()) return false;
                        bool changed{};
                        for (std::size_t i = 0; i < heights.size(); ++i) {
                            const auto& piece = start->pieces[i];
                            if (piece.id != type) return false;
                            if (piece.box.low.y == heights[i]) continue;
                            if (!piece.box.intersects(pos)) return false;
                            changed = true;
                        }
                        if (!changed) return false;
                    }
                    return true;
                };
                if (!valid(change.igloos, 12, "minecraft:iglu") ||
                    !valid(change.ruins, ColumnStructures::max_ruin_pieces, "minecraft:orp")) return false;
            }
        }
        if (elders.size()>4096 || carts.size()>4096-elders.size() ||
            ((!elders.empty() || !carts.empty()) &&
             (level!=contracts::DimensionId::overworld || index.references().empty()))) return false;
        if (!elders.empty()) {
            std::array<std::uint8_t,256> seen{};
            for (auto p : elders) {
                if (!contracts::within_border(p) || contracts::chunk_of(p)!=pos ||
                    !bundle.shape(level).contains_y(p.y)) return false;
                const unsigned flag=p.y==42 ? 1 : p.y==45 ? 2 : p.y==53 ? 4 : 0;
                auto& mask=seen[(p.z&15)*16+(p.x&15)];
                if (!flag || (mask&flag)) return false;
                mask|=flag;
            }
        }
        for (const auto& cart : carts)
            if (!writes.contains(cart.cell)) return false;
        if (objects.size() > 4096 || objects.size() > writes.size()) return false;
        for (const auto& [p, device] : objects) {
            const auto found = writes.find(p);
            if (found == writes.end() || !device.fits(found->second)) return false;
        }
        for (const auto& [p, state] : writes) {
            if (!contracts::within_border(p) || contracts::chunk_of(p) != pos || !bundle.shape(level).contains_y(p.y) ||
                state.is_unloaded() || !BlockState::decode(state.raw()) ||
                (needs_device(state) && !objects.contains(p)))
                return false;
        }
        return true;
    }
};

// Compilation can resolve template and registry resources at the server
// boundary. The engine only sees immutable, seed-bound placement rules.
class StructureProgram {
public:
    using Handle = std::shared_ptr<const StructureProgram>;
    using ChunkPos = contracts::ChunkPos;
    // nullopt permits prediction. An engaged, empty index means a known
    // column without structures and must suppress a prospective start.
    using Existing = StructureBirth::Lookup;

    virtual ~StructureProgram() = default;
    // Consult the saved start in a loaded column, without generating terrain or taking a ticket.
    [[nodiscard]] virtual const BiomePopulation::Pool* structure_population(
        const ColumnStructures&, contracts::BlockPos, BiomePopulation::Category) const noexcept { return nullptr; }
    // A present pool with zero weight suppresses the biome pool. Resolve
    // only stored references for types that actually override this category.
    [[nodiscard]] virtual const BiomePopulation::Pool* piece_pool(
        std::string_view, BiomePopulation::Category) const noexcept { return nullptr; }

    [[nodiscard]] virtual bool population_needs_floor() const noexcept { return false; }
    // Some overrides span the union envelope, including voids between
    // rooms. Others only affect the interior of individual pieces.
    [[nodiscard]] virtual bool population_covers(const StructureStart& start, contracts::BlockPos p,
                                                  BiomePopulation::Category, BlockState) const noexcept {
        return start.contains(p);
    }

    template<class Lookup>
    [[nodiscard]] const BiomePopulation::Pool* saved_population(
        const ColumnStructures& here, contracts::BlockPos pos, BiomePopulation::Category category,
        Lookup&& lookup, BlockState floor = {}) const noexcept {
        if (const auto* local = structure_population(here, pos, category)) return local;
        const auto cell = contracts::chunk_of(pos);
        for (const auto& reference : here.references()) {
            const auto* pool = piece_pool(reference.id, category);
            if (!pool) continue;
            for (const auto origin : reference.origins) {
                const auto* source = origin == cell ? &here : lookup(origin);
                if (!source) continue;
                const auto* start = source->start(reference.id);
                if (start && population_covers(*start,pos,category,floor)) return pool;
            }
        }
        return nullptr;
    }

    [[nodiscard]] virtual bool black_cat_site(
        const ColumnStructures&, contracts::BlockPos) const noexcept { return false; }
    [[nodiscard]] std::optional<contracts::BlockPos> dolphin_site(contracts::BlockPos at,
        const std::function<const ColumnStructures*(ChunkPos)>& saved) const;
    [[nodiscard]] std::optional<contracts::BlockPos> eye_site(contracts::BlockPos at,
        const std::function<const ColumnStructures*(ChunkPos)>& saved) const;
    [[nodiscard]] std::optional<MapTarget> map_target(contracts::BlockPos at, std::span<const std::string> names, bool unused,
        const std::function<const ColumnStructures*(ChunkPos)>& saved) const;
    // Claim an unvisited or partially generated start without loading
    // terrain. Fully generated columns use ColumnStructures::claim.
    [[nodiscard]] bool claim_pending(const contracts::VersionBundle&, const MapTarget&,
                                     PendingStructures&, std::size_t& pending_bytes) const;
    [[nodiscard]] virtual const StructureLayout& layout() const noexcept = 0;
    [[nodiscard]] virtual bool matches(const contracts::VersionBundle&, std::uint64_t seed,
                                       contracts::DimensionId) const noexcept = 0;
    // Spatial callers pass the exact dimension source, including its biome
    // field. The default admits only the original flat placement contract.
    [[nodiscard]] virtual bool matches_terrain(const Terrain* source) const noexcept { return !source; }
    [[nodiscard]] virtual std::expected<StructureBirth, std::string> column(
        ChunkPos, const Existing&) const = 0;
    // A saved intermediate can only advance if the program recognizes
    // its exact stage and can retain every existing structure and cell.
    // An unindexed stage can carry independent terrain or pending work.
    [[nodiscard]] virtual std::expected<StructureBirth, std::string> resume(
        ChunkPos, const PendingStructureColumn&, const Existing&) const {
        return std::unexpected("unsupported unfinished structure column");
    }
    // Only a proposal without terrain, residents or scheduled work may
    // keep just its structure index if the source cannot continue it.
    [[nodiscard]] virtual bool proposal(ChunkPos, const PendingStructureColumn&) const { return false; }
    // The same column without what a saved neighbour began and this source
    // cannot continue.
    [[nodiscard]] virtual std::expected<StructureBirth, std::string> column_apart(
        ChunkPos pos, const Existing& existing) const { return column(pos, existing); }
    // Told when `settle` leaves something out.
    virtual void skipped(ChunkPos, std::string_view) const noexcept {}

    // The structures of a column that enters the world now, prepared for the
    // store. A world must go on where a pack changed under it, a neighbour
    // came from elsewhere or the store has no room for more origins: the
    // column may omit proposals but never retained work. Every
    // choice follows from the saved state, so a replay repeats it. `room`
    // tells whether the store takes the result.
    using Room = std::function<bool(const StructureBirth&)>;
    [[nodiscard]] StructureBirth settle(const contracts::VersionBundle&, contracts::DimensionId, ChunkPos,
                                        const PendingStructureColumn* stage, const Existing&,
                                        const StructureBirth::Partial&, const Room& room) const;

    // Opt in to deterministic reconstruction only with a stable identity
    // binding the source pack, biome, surface and ordered set selection.
    [[nodiscard]] virtual std::span<const std::byte> source_identity() const noexcept { return {}; }
    [[nodiscard]] virtual std::expected<PendingStructureColumn, std::string> initial(ChunkPos) const {
        return std::unexpected("structure starts cannot be reproduced by this source");
    }
    // Predict starts without loading columns or consuming references.
    [[nodiscard]] virtual std::expected<std::vector<std::string>, std::string> predict(ChunkPos) const = 0;
    // The member of one set that starts here, if it is a wanted one. A search
    // asks this at every site, so a source answers without the other sets.
    using Wanted = std::function<bool(std::string_view)>;
    [[nodiscard]] virtual std::expected<std::optional<std::string>, std::string> predict_member(
        ChunkPos pos, std::size_t set, const Wanted& wanted) const;

    // Sites without a saved column that one map may ask for. Nothing is found
    // beyond them. A map that must lead somewhere new searches a hundred
    // regions in each direction, 40,401 sites for one set of structures.
    static constexpr std::size_t map_sites = 1u << 16;
};

using StructurePrograms = std::array<StructureProgram::Handle, contracts::dimension_count>;

} // namespace circuit::gameplay
