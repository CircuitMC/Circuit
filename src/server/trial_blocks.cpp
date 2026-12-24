// SPDX-License-Identifier: AGPL-3.0-only
#include "trial_blocks.hpp"
#include "generation_guard.hpp"
#include "excavation_data.hpp"
#include <numeric>
#include "structure_json.hpp"
#include "structure_order.hpp"
#include "structure_trial.hpp"
#include "terrain_noise.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/decoration_random.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <bit>
#include <cmath>
#include <mutex>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using gameplay::BlockEntity;
using gameplay::BlockState;
using gameplay::Terrain;
using structure_json::bad;
namespace registry = gameplay::registry;
namespace draw = gameplay::decoration;

struct Row {
    struct Edit {
        unsigned index;
        Terrain::MaterialId material;
    };
    // The plan retains the immutable template objects. A copied container
    // gets its seed only in the column that actually includes the cell.
    struct Object {
        const BlockEntity* source;
        std::int64_t seed;
        std::string table{};
    };
    std::vector<Edit> edits;
    std::map<BlockPos, Object> objects;
};

class TrialLayer {
    struct Slot {
        ChunkPos key{};
        std::shared_ptr<const Row> row;
    };
    Terrain::Handle ground_;
    TrialPlan plan_;
    std::uint64_t seed_;
    std::array<std::uint64_t,2> weights_;
    std::map<std::uint32_t, Terrain::MaterialId> slots_;
    std::vector<std::string> names_;
    std::map<Terrain::MaterialId,Terrain::MaterialId> submerged_;
    mutable std::mutex lock_;
    mutable std::array<Slot,16> cache_{};

    Terrain::MaterialId process(const TrialProcessors& list, BlockPos p, Terrain::MaterialId source) const {
        gameplay::LevelRandom random(std::bit_cast<std::int64_t>(terrain_position_seed(p.x, p.y, p.z)));
        for (const auto& rule : list.rules)
            if (names_.at(source) == rule.input && random.next_float() < rule.probability)
                return slots_.at(rule.output);
        return source;
    }

    struct Selection {
        Terrain::MaterialId state;
        const TrialProcessors::Cap* cap{};
    };

    std::vector<Selection> finalize(const Piece& piece, const TrialProcessors& list) const {
        const auto& geometry = *piece.element->geometry;
        std::vector<Selection> result;
        result.reserve(geometry.cell_count());
        geometry.visit_all(piece.origin,piece.rotation,[&](BlockPos p, auto raw, const BlockEntity*) {
            result.push_back({process(list,p,slots_.at(raw))});
        });

        // Each cap starts with the same permutation. Earlier replacements
        // stay visible to later predicates. Never clip the lottery to a
        // column or consume the decoration stream of the requesting chunk.
        const auto p = piece.origin;
        gameplay::LevelRandom world(std::bit_cast<std::int64_t>(seed_));
        const auto salt = std::bit_cast<std::uint64_t>(world.next_long()) ^ terrain_position_seed(p.x,p.y,p.z);
        gameplay::LevelRandom stream(std::bit_cast<std::int64_t>(salt));
        std::vector<std::int32_t> order(result.size());
        std::iota(order.begin(),order.end(),0);
        for (auto i = static_cast<std::int32_t>(order.size()); i > 1; --i)
            std::swap(order[i-1],order[stream.next_int(i)]);
        for (const auto& cap : list.caps) {
            int remaining = cap.limit;
            for (const auto i : order) {
                if (!remaining) break;
                auto& cell = result[i];
                if (!cap.replaceable.contains(names_.at(cell.state))) continue;
                cell = {slots_.at(cap.output),&cap};
                --remaining;
            }
        }
        return result;
    }

    void paint(ChunkPos target, TrialSlices& slices, Row& out, Terrain::Cells& scratch) const {
        std::ranges::sort(slices, {}, &TrialSlice::ordinal);
        auto tail = std::span(slices);
        std::size_t work = 4u << 20;
        while (!tail.empty()) {
            const auto key = tail.front().ordinal;
            const auto end = std::ranges::find_if(tail, [key](const auto& slice) { return slice.ordinal != key; });
            auto group = tail.first(static_cast<std::size_t>(end - tail.begin()));
            tail = tail.subspan(group.size());
            order_slices(group);
            auto random = draw::stream(seed_, weights_, target.x, target.z, 3, key);
            for (const auto& slice : group) {
                const auto& piece = slice.piece;
                const auto& entry = *piece.element;
                const auto* processors = entry.processors.get();
                const auto cost = 1 + (processors ? processors->rules.size() + 3 * processors->caps.size() : 0);
                if (entry.geometry->cell_count() > work / cost) bad("excessive trial placement work");
                work -= entry.geometry->cell_count() * cost;
                std::vector<Selection> selected;
                if (processors && !processors->caps.empty()) selected = finalize(piece,*processors);
                std::size_t next{};
                entry.geometry->visit_all(piece.origin, piece.rotation,
                    [&](BlockPos p, std::uint32_t raw, const BlockEntity* object) {
                        const auto ordinal = next++;
                        if (chunk_of(p) != target) return;
                        if (!ground_->shape().contains_y(p.y)) bad("trial cell outside dimension");
                        const auto index = static_cast<unsigned>((p.y - ground_->shape().min_y) * 256 +
                                                                 (p.z & 15) * 16 + (p.x & 15));
                        auto& prior = scratch.at(index);
                        if (processors && processors->preserved.contains(names_.at(prior))) return;
                        const auto original = slots_.at(raw);
                        const auto chosen = selected.empty()
                            ? Selection{processors ? process(*processors,p,original) : original}
                            : selected.at(ordinal);
                        auto placed = chosen.state;
                        if (entry.waterlog && names_.at(prior) == "minecraft:water")
                            if (const auto wet = submerged_.find(placed); wet != submerged_.end()) placed = wet->second;
                        prior = placed;
                        out.edits.push_back({index, prior});
                        if (chosen.cap) {
                            gameplay::LevelRandom loot(std::bit_cast<std::int64_t>(terrain_position_seed(p.x,p.y,p.z)));
                            out.objects.insert_or_assign(p,Row::Object{nullptr,loot.next_long(),chosen.cap->table});
                            return;
                        }
                        if (!object) {
                            out.objects.erase(p);
                            return;
                        }
                        // Even an empty barrel or hopper advances the placement
                        // stream. Vaults, beds and trial spawners do not.
                        std::int64_t seed{};
                        if (!object->slots.empty()) {
                            const auto value = std::bit_cast<std::int64_t>(draw::long_word(random));
                            if (object->loot) seed = value;
                        }
                        if (object->loot && !seed) bad("unrepresentable zero loot seed");
                        out.objects.insert_or_assign(p, Row::Object{object,seed});
                    });
            }
        }
    }

    std::shared_ptr<const Row> row(ChunkPos pos, Terrain::Cells* cells) const {
        auto& slot = cache_[(pos.x & 3) + (pos.z & 3) * 4];
        {
            const std::lock_guard guard(lock_);
            if (slot.row && slot.key == pos) return slot.row;
        }
        auto edits = std::make_shared<Row>();
        auto slices = plan_(pos);
        if (!slices.empty()) {
            Terrain::Cells local;
            if (!cells) {
                local = ground_->column(pos);
                cells = &local;
            }
            paint(pos, slices, *edits, *cells);
        }
        if (edits->edits.capacity() <= 16384 && edits->objects.size() <= 128) {
            const std::lock_guard guard(lock_);
            slot = {pos, edits};
        }
        return edits;
    }

public:
    TrialLayer(std::uint64_t seed, Terrain::Handle ground, TrialPlan plan, const Catalog& catalog,
               std::vector<BlockState>& palette)
        : ground_(std::move(ground)), plan_(std::move(plan)), seed_(seed), weights_(draw::weights(seed)) {
        for (std::size_t i = 0; i < palette.size(); ++i)
            slots_.emplace(palette[i].raw(), static_cast<Terrain::MaterialId>(i));
        const auto add = [&](std::uint32_t raw) {
            if (slots_.contains(raw)) return;
            const auto state = BlockState::decode(raw);
            if (!state || state->is_unloaded() || palette.size() >= Terrain::material_limit)
                bad("trial material cannot fit in palette");
            slots_.emplace(raw, static_cast<Terrain::MaterialId>(palette.size()));
            palette.push_back(*state);
        };
        const auto register_wet = [&](std::uint32_t state) {
            const auto slot = slots_.at(state);
            const auto key = gameplay::physics::registry_state_of(palette.at(slot));
            if (!key || !registry::block_of(*key)) bad("unregistered template material");
            const auto raw = *key;
            auto properties = registry::properties(raw);
            const auto water = std::ranges::find(properties,"waterlogged",&registry::Property::first);
            if (water == properties.end() || water->second != "false") return;
            water->second = "true";
            for (auto& [field,value] : properties) if (field == "lit") value = "false";
            const auto wet = registry::state_of(*registry::block_of(raw),properties);
            if (!wet) bad("unrepresentable waterlogged template");
            const auto block = gameplay::physics::modeled_state_of(*wet).value_or(BlockState::registered(*wet));
            if (gameplay::physics::registry_state_of(block) != wet) bad("lossy waterlogged template");
            add(block.raw());
            submerged_.emplace(slot,slots_.at(block.raw()));
        };
        std::set<const PreparedTemplate*> visited, liquids;
        std::set<std::uint32_t> considered;
        for (const auto& [name,pool] : catalog.pools) for (const auto& entry : pool->entries) {
            if (!entry.underground || !entry.geometry) continue;
            if (visited.insert(entry.geometry.get()).second) entry.geometry->visit_states(add);
            if (entry.waterlog && liquids.insert(entry.geometry.get()).second)
                entry.geometry->visit_states([&](auto state) {
                    if (considered.insert(state).second) register_wet(state);
                });
            if (entry.processors) {
                for (const auto& rule : entry.processors->rules) {
                    add(rule.output);
                    if (entry.waterlog && considered.insert(rule.output).second) register_wet(rule.output);
                }
                for (const auto& cap : entry.processors->caps) add(cap.output);
            }
        }
        for (const auto& state : palette) {
            const auto raw = gameplay::physics::registry_state_of(state);
            const auto key = raw ? registry::block_of(*raw) : std::nullopt;
            if (!key) bad("missing trial palette registry entry");
            names_.push_back("minecraft:" + std::string(registry::game_name(*key)));
        }
    }

    Terrain::Cells column(ChunkPos pos) const {
        auto cells = ground_->column(pos);
        const auto edits = row(pos, &cells);
        for (const auto& edit : edits->edits) cells.at(edit.index) = edit.material;
        return cells;
    }

    void populate(ChunkPos pos, Terrain::BlockEntities& objects) const {
        const auto edits = row(pos, nullptr);
        const auto origin = chunk_origin(pos, ground_->shape().min_y);
        if (!objects.empty()) for (const auto& edit : edits->edits) {
            const auto i = static_cast<int>(edit.index);
            objects.erase({origin.x + (i & 15), origin.y + (i >> 8), origin.z + ((i >> 4) & 15)});
        }
        for (const auto& [p,item] : edits->objects) {
            auto box = item.source ? *item.source : buried(item.table,item.seed);
            if (item.source) box.loot.seed = item.seed;
            if (!box.valid_loot() || !box.valid_treasure() || !objects.emplace(p, std::move(box)).second)
                bad("invalid template object placement");
        }
    }
};
} // namespace

Terrain::Handle trials(const VersionBundle& bundle, std::uint64_t seed, const Catalog& catalog,
                       Terrain::Handle ground, TrialPlan plan) {
    if (!ground || !plan || !ground->matches(bundle,seed)) bad("invalid trial layer");
    std::vector<BlockState> palette(ground->palette().begin(), ground->palette().end());
    auto source = std::make_shared<TrialLayer>(seed, ground, std::move(plan), catalog, palette);
    return guarded_features(bundle, std::move(ground), std::move(palette),
        [source](ChunkPos pos) { return source->column(pos); }, {},
        [source](ChunkPos pos, Terrain::BlockEntities& boxes) { source->populate(pos, boxes); });
}

// Fitted to isolated 9 by 9 by 9 rooms in four constant-density slabs.
// The box includes both faces. There is no attenuation inside the piece.
void encapsulate(ChunkPos pos, std::span<double> density, const gameplay::StructureBox& box, int bottom) {
    static const auto weights = [] {
        std::array<double,144> values{};
        for (unsigned i = 0; i < values.size(); ++i) values[i] = .8 * (1 - std::sqrt(i)/12);
        return values;
    }();
    const auto origin = chunk_origin(pos);
    const auto first = std::max(bottom, box.low.y - 11);
    const auto end = std::min(bottom + static_cast<int>(density.size() / 256), box.high.y + 12);
    for (int z = 0; z < 16; ++z) for (int x = 0; x < 16; ++x) {
        const int dx = std::max({0, origin.x + x - box.high.x, box.low.x - origin.x - x});
        const int dz = std::max({0, origin.z + z - box.high.z, box.low.z - origin.z - z});
        if (dx >= 12 || dz >= 12) continue;
        const auto plane = dx*dx + dz*dz;
        if (plane >= 144) continue;
        for (int y = first; y < end; ++y) {
            const auto dy = std::max({0, y - box.high.y, box.low.y - y});
            const auto square = plane + dy*dy;
            if (square < 144) density[(y-bottom)*256 + z*16 + x] += weights[square];
        }
    }
}
} // namespace circuit::server::jigsaw
