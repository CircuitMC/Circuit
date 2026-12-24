// SPDX-License-Identifier: AGPL-3.0-only
#include "settlement_blocks.hpp"
#include "settlement_data.hpp"
#include "feature_program.hpp"
#include "structure_json.hpp"
#include "structure_order.hpp"
#include "terrain_noise.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/campfire.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <bit>
#include <cmath>
#include <utility>
#include <circuit/gameplay/physics.hpp>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using gameplay::BlockState;
using gameplay::Terrain;
using features::Window;
using features::Slot;
using features::Stream;
using structure_json::bad;
namespace draw = gameplay::decoration;
namespace registry = gameplay::registry;

BlockPos rotate(BlockPos p, unsigned turn, BlockPos origin) {
    for (unsigned i = 0; i < turn; ++i) p = {-p.z,p.y,p.x};
    return {origin.x+p.x, origin.y+p.y, origin.z+p.z};
}

bool distance_roll(const std::optional<SettlementRules::Range>& gate, BlockPos where, BlockPos reference,
                   gameplay::LevelRandom& stream) {
    if (!gate) return true;
    const int delta = gate->axis == 'x' ? where.x-reference.x :
                      gate->axis == 'z' ? where.z-reference.z : where.y-reference.y;
    const auto distance = std::clamp(std::abs(delta),gate->near,gate->far);
    const float ratio = static_cast<float>(distance - gate->near) / static_cast<float>(gate->far - gate->near);
    return stream.next_float() <= gate->minimum + ratio * (gate->maximum - gate->minimum);
}

class SurfacePlacement {
    using Part = SettlementElement::Part;
    using Cell = SettlementSource::Cell;
    struct Order {
        BlockPos site;
        Slot slot;
        const gameplay::BlockEntity* object;
        bool fireplace;
    };

    VersionBundle version_;
    DimensionId level_;
    SettlementPlan plan_;
    std::map<std::uint32_t,Slot> indices_;
    std::map<Slot,Slot> wet_;
    std::vector<std::string> names_;
    std::map<std::string,features::Action,std::less<>> placed_;

    void add(features::Materials& palette, const Material& state) {
        for (auto raw : state.states) {
            if (indices_.contains(raw)) continue;
            const auto block = BlockState::decode(raw);
            if (!block || block->is_unloaded()) bad("unrepresentable settlement material");
            const auto slot = palette.add(*block,true);
            indices_.emplace(raw,slot);
            const auto name = palette[slot].name;
            if (name.ends_with("_log") || name.ends_with("_wood")) palette.logs.set(slot);
            if (palette[slot].leaves && !palette.distance.contains(slot)) {
                std::array<Slot,8> alternatives{};
                for (int n = 1; n <= 7; ++n) alternatives[n] = palette.alter(slot,"distance",std::to_string(n));
                for (int n = 1; n <= 7; ++n) palette.distance[alternatives[n]] = alternatives;
            }
            add_water(palette,slot);
        }
    }

    void add_water(features::Materials& palette, Slot slot) {
        const auto raw = palette[slot].raw;
        auto values = registry::properties(raw);
        const auto field = [&](std::string_view key) {
            return std::ranges::find(values,key,&registry::Property::first);
        };
        const auto wet = field("waterlogged");
        if (wet == values.end() || wet->second != "false") return;
        wet->second = "true";
        if (const auto lit = field("lit"); lit != values.end()) lit->second = "false";
        const auto changed = registry::state_of(*registry::block_of(raw),values);
        if (!changed) bad("unrepresentable waterlogged settlement material");
        const auto block = gameplay::physics::modeled_state_of(*changed).value_or(BlockState::registered(*changed));
        const auto submerged = palette.add(block,true);
        if (palette[submerged].raw != *changed) bad("lossy waterlogged settlement material");
        wet_.emplace(slot,submerged);
    }

    bool matches(const features::Materials& palette, const SettlementRules::Match& rule, Slot input,
                 gameplay::LevelRandom& stream) const {
        using enum SettlementRules::Match::Form;
        switch (rule.form) {
        case any: return true;
        case state: return palette[input].block.raw() == rule.state;
        case block: return names_.at(input) == rule.block;
        case random_block: return names_.at(input) == rule.block && stream.next_float() < rule.chance;
        case tag: return rule.tag.contains(names_.at(input));
        }
        return false;
    }

    // Check predicates at the transformed position, against the unturned
    // input state and before moving a road cell down to the terrain.
    const Material* process(Window& w, const Part& part, const Cell& cell, BlockPos site,
                            BlockPos reference, std::size_t& budget) const {
        const auto* state = &cell.state;
        if (!part.rules) return state;
        const auto original = w.get(site);
        const auto seed = std::bit_cast<std::int64_t>(terrain_position_seed(site.x,site.y,site.z));
        for (const auto& step : part.rules->sequence) {
            if (!budget) bad("excessive settlement processing");
            --budget;
            gameplay::LevelRandom random(seed);
            const auto input = indices_.at(state->states.front());
            if (step.protected_terrain && matches(w.plan.materials,*step.protected_terrain,original,random))
                return nullptr;
            if (step.integrity && (!step.rottable || matches(w.plan.materials,*step.rottable,input,random)) &&
                random.next_float() > *step.integrity) return nullptr;
            for (const auto& rule : step.tests) {
                if (!budget) bad("excessive settlement predicates");
                --budget;
                if (matches(w.plan.materials,rule.incoming,input,random) &&
                    matches(w.plan.materials,rule.terrain,original,random) &&
                    distance_roll(rule.range,site,reference,random)) {
                    state = &rule.output;
                    break;
                }
            }
        }
        return state;
    }

    void write(Window& w, const Order& order, Stream& stream) const {
        if (!order.object && !order.fireplace) {
            if (!w.stamp(order.site,order.slot)) bad("invalid settlement write");
            return;
        }
        gameplay::BlockEntity value;
        if (order.object) value = *order.object;
        else {
            value.kind = w.plan.materials[order.slot].block.type();
            value.slots.resize(4);
            value.campfire.emplace();
            if (!value.valid_campfire()) bad("invalid replacement campfire");
        }
        if (value.loot || value.kind == gameplay::BlockType::chest || value.kind == gameplay::BlockType::barrel ||
            value.kind == gameplay::BlockType::dispenser) {
            const auto seed = std::bit_cast<std::int64_t>(draw::long_word(stream.source));
            if (value.loot) {
                if (!seed) bad("unrepresentable settlement loot seed");
                value.loot.seed = seed;
            }
        }
        if (!w.install(order.site,order.slot,std::move(value))) bad("invalid settlement furniture");
    }

    // A road's cells sample a common input surface before the first
    // write. Later list members and separate structures see the result.
    void apply(Window& w, const SettlementSlice& slice, const Part& part,
               Stream& stream, std::size_t& budget) const {
        const auto& piece = slice.piece;
        const auto turn = static_cast<unsigned>(piece.rotation);
        if (turn >= 4 || part.source->cells.size() > budget) bad("invalid or oversized settlement piece");
        budget -= part.source->cells.size();
        std::vector<Order> buffer;
        std::array<std::optional<int>,256> profile{};
        for (const auto& cell : part.source->cells) {
            auto p = rotate(cell.offset,turn,piece.origin);
            if (chunk_of(p) != w.source) continue;
            const auto* chosen = process(w,part,cell,p,slice.reference,budget);
            if (!chosen) continue;
            auto slot = indices_.at(chosen->states[turn]);
            if (part.legacy && w.plan.materials[slot].name == "air") continue;
            if (piece.element->follows_surface) {
                auto& y = profile[(p.z & 15)*16+(p.x & 15)];
                if (!y) {
                    if (std::cmp_greater(w.plan.shape.height,budget)) bad("excessive settlement road profile");
                    budget -= w.plan.shape.height;
                    y = w.top(p,features::Surface::world);
                }
                p.y = *y - 1 + cell.offset.y;
            }
            if (!w.inside(p)) continue;
            if (const auto wet = wet_.find(slot); wet != wet_.end() && w.at(p).water)
                slot = wet->second;
            const auto* actor = chosen == &cell.state ? cell.object.get() : nullptr;
            buffer.push_back({p,slot,actor,!actor && chosen->object == "campfire"});
        }
        for (const auto& item : buffer) write(w,item,stream);
    }

public:
    SurfacePlacement(const VersionBundle& bundle, const data::DataPacks& packs, const Catalog& catalog,
                     features::Program& program, SettlementPlan plan, features::Mask eligible)
        : version_(bundle), level_(catalog.level), plan_(std::move(plan)) {
        auto& table = program.materials;
        features::Compiler compiler{bundle,packs,program};
        std::set<const SettlementSource*> sources;
        std::set<const SettlementRules*> rules;
        for (const auto& [name,pool] : catalog.pools) for (const auto& entry : pool->entries) {
            const auto* element = entry.settlement.get();
            if (!element) continue;
            if (!element->feature.empty() && !placed_.contains(element->feature)) {
                const auto spec = compiler.resource("worldgen/placed_feature",element->feature);
                placed_.emplace(element->feature,compiler.placed(spec,eligible));
            }
            for (const auto& part : element->parts) {
                if (sources.insert(part.source.get()).second) {
                    if (!part.source->residents.empty()) {
                        check_settlement_population(bundle,part);
                        program.at_birth = &settlement_birth;
                        program.residents = true;
                    }
                    for (const auto& cell : part.source->cells) add(table,cell.state);
                }
                if (part.rules && rules.insert(part.rules.get()).second)
                    for (const auto& step : part.rules->sequence)
                        for (const auto& test : step.tests) add(table,test.output);
            }
        }
        for (const auto& slot : table.slots) names_.emplace_back("minecraft:" + std::string(slot.name));
    }

    // The four columns whose writes are applied before those of this source. A
    // feature in a piece on the border would otherwise take their pieces for
    // open ground and overwrite them.
    void show_earlier(Window& w, unsigned stage) const {
        for (const auto& [x,z] : {std::pair{-1,-1},{0,-1},{1,-1},{-1,0}}) {
            const contracts::ChunkPos pos{w.source.x + x,w.source.z + z};
            if (!w.inside({pos.x * 16,w.plan.shape.min_y,pos.z * 16})) continue;
            Window other(w.plan,pos);
            try {
                auto slices = plan_(pos);
                if (slices.empty()) continue;
                build(other,slices,stage,false);
            } catch (const std::invalid_argument&) {
                // Its own pass fails in the same way and leaves nothing behind.
                continue;
            }
            const auto base = contracts::chunk_origin(pos,w.plan.shape.min_y);
            const auto edits = other.finish();
            for (const auto& change : edits[4])
                w.underlay({base.x + change.cell % 16,base.y + change.cell / 256,base.z + change.cell / 16 % 16},change.state);
        }
    }

    bool place(Window& w, unsigned stage) const {
        auto slices = plan_(w.source);
        if (w.plan.biomes.revised && std::ranges::any_of(slices,[&](const auto& slice) {
                return !slice.piece.element->settlement->feature.empty() && chunk_of(slice.piece.origin) == w.source;
            })) show_earlier(w,stage);
        build(w,slices,stage,true);
        return !slices.empty();
    }

    void build(Window& w, SettlementSlices& slices, unsigned stage, bool features) const {
        std::ranges::sort(slices, {}, &SettlementSlice::ordinal);
        auto rest = std::span(slices);
        std::size_t budget = 4u << 20;
        while (!rest.empty()) {
            const auto ordinal = rest.front().ordinal;
            const auto next = std::ranges::find_if(rest,[ordinal](const auto& s) { return s.ordinal != ordinal; });
            auto group = rest.first(static_cast<std::size_t>(next - rest.begin()));
            rest = rest.subspan(group.size());
            order_slices(group);
            Stream stream{draw::stream(w.plan.seed,w.plan.factors,w.source.x,w.source.z,stage,ordinal)};
            for (const auto& slice : group) {
                const auto& piece = slice.piece;
                const auto& element = *piece.element->settlement;
                if (!element.feature.empty()) {
                    if (features && chunk_of(piece.origin) == w.source)
                        (void)placed_.at(element.feature)(w,piece.origin,stream);
                    continue;
                }
                unsigned index{};
                for (const auto& part : element.parts) {
                    apply(w,slice,part,stream,budget);
                    if (features && !part.source->residents.empty())
                        populate_settlement(version_,w,slice,part,index,level_,stage);
                    ++index;
                }
            }
        }
    }
};
} // namespace

Terrain::Handle settlements(const VersionBundle& bundle, const data::DataPacks& packs,
    const BiomeMap& biomes, std::uint64_t seed, const Catalog& catalog, Terrain::Handle ground, SettlementPlan plan, unsigned stage) {
    if (!ground || !plan || !ground->matches(bundle,seed)) bad("invalid settlement layer");
    auto program = features::prepare_features(bundle,ground,biomes,seed);
    const auto size = biomes.field ? biomes.field->palette().size() : 1;
    features::Mask eligible;
    if (!size || size > eligible.size()) bad("invalid settlement biome mask");
    for (std::size_t i = 0; i < size; ++i) eligible.set(i);
    auto pass = std::make_shared<SurfacePlacement>(bundle,packs,catalog,program,std::move(plan),eligible);
    program.placements.push_back({stage,0,eligible,[pass,stage](Window& w, BlockPos, Stream&) { return pass->place(w,stage); }});
    return features::apply_features(bundle,std::move(ground),std::move(program));
}

} // namespace circuit::server::jigsaw
