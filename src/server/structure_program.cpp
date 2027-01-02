// SPDX-License-Identifier: AGPL-3.0-only
#include "biome_source.hpp"
#include "structure_assembly.hpp"
#include "generation_guard.hpp"
#include "structure_settlement.hpp"
#include "structure_surface.hpp"
#include "settlement_blocks.hpp"
#include "portal_blocks.hpp"
#include "structure_trial.hpp"
#include "structure_trial_cache.hpp"
#include "trial_blocks.hpp"
#include "structure_fossil.hpp"
#include "structure_treasure.hpp"
#include "structure_igloo.hpp"
#include "ruin_slice.hpp"
#include "igloo_population.hpp"
#include "structure_hut.hpp"
#include "structure_fortress.hpp"
#include "structure_stronghold.hpp"
#include "structure_mine.hpp"
#include "structure_temple.hpp"
#include "structure_monument.hpp"
#include "structure_city.hpp"
#include "structure_mansion.hpp"
#include "tile_cache.hpp"
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/world_types.hpp>
#include "structure_stages.hpp"
#include "structure_overlay.hpp"
#include <circuit/protocol/nbt.hpp>
#include <algorithm>
#include <bit>
#include <stdexcept>

namespace circuit::server {
namespace {
using namespace contracts;
using gameplay::ColumnStructures;
using gameplay::StructureBirth;
using gameplay::StructureBox;
using gameplay::StructureLayout;
using gameplay::StructureProgram;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

Tag settlement_element(const jigsaw::Entry& entry) {
    const auto& shape = *entry.settlement;
    const auto descriptor = [&](std::string type) {
        auto tag = Tag::compound();
        tag.set("element_type", Tag::string(std::move(type)));
        tag.set("projection", Tag::string(entry.follows_surface ? "terrain_matching" : "rigid"));
        return tag;
    };
    if (!shape.feature.empty()) {
        auto tag = descriptor("minecraft:feature_pool_element");
        tag.set("feature", Tag::string(shape.feature));
        return tag;
    }
    const auto element = [&](const auto& part) {
        auto tag = descriptor(part.legacy ? "minecraft:legacy_single_pool_element" : "minecraft:single_pool_element");
        tag.set("location", Tag::string(part.location));
        if (!part.processors.empty()) tag.set("processors", Tag::string(part.processors));
        else tag.set("processors", Tag::compound()).set("processors", Tag::list(TagType::end));
        return tag;
    };
    if (!shape.list) return element(shape.parts.at(0));
    auto tag = descriptor("minecraft:list_pool_element");
    auto& list = tag.set("elements", Tag::list(TagType::compound));
    for (const auto& part : shape.parts) list.push(element(part));
    return tag;
}

Tag child(const jigsaw::Piece& piece, int ground) {
    auto result = Tag::compound();
    const auto& [lo, hi] = piece.box;
    result.set("BB", Tag::int_array({lo.x, lo.y, lo.z, hi.x, hi.y, hi.z}));
    result.set("GD", Tag::int_(0));
    constexpr const char* names[] = {"NONE", "CLOCKWISE_90", "CLOCKWISE_180", "COUNTERCLOCKWISE_90"};
    if (piece.element->hall) {
        result.set("id",Tag::string(piece.reflection ? "minecraft:wmp" : "minecraft:ecp"));
        result.set("GD",Tag::int_(piece.branch));
        result.set("O",Tag::int_(2));
        result.set("TPX",Tag::int_(piece.origin.x));
        result.set("TPY",Tag::int_(piece.origin.y));
        result.set("TPZ",Tag::int_(piece.origin.z));
        result.set("Template",Tag::string(piece.element->location));
        result.set("Rot",Tag::string(names[static_cast<unsigned>(piece.rotation)]));
        if (piece.reflection) {
            constexpr const char* reflections[]{"NONE","LEFT_RIGHT","FRONT_BACK"};
            result.set("Mi",Tag::string(reflections[static_cast<unsigned>(*piece.reflection)]));
        } else result.set("OW",Tag::boolean(piece.overwrite));
        return result;
    }
    if (piece.reef) {
        result.set("id",Tag::string(piece.element->location));
        result.set("O",Tag::int_(static_cast<int>(piece.rotation)));
        return result;
    }
    if (piece.temple) {
        const auto& spec = *piece.temple;
        const bool desert = spec.kind == jigsaw::Temple::desert;
        result.set("id",Tag::string(piece.element->location));
        result.set("O",Tag::int_(static_cast<int>(piece.rotation)));
        result.set("Width",Tag::int_(desert ? 21 : 12));
        result.set("Height",Tag::int_(desert ? 15 : 10));
        result.set("Depth",Tag::int_(desert ? 21 : 15));
        result.set("HPos",Tag::int_(piece.occupied ? spec.surface : -1));
        const auto placed = [&](int depth) { return Tag::boolean(piece.occupied && lo.y-depth >= spec.bottom); };
        if (desert) {
            for (int n=0;n<4;++n) result.set("hasPlacedChest"+std::to_string(n),placed(11));
        } else {
            for (auto key : {"placedMainChest","placedHiddenChest"}) result.set(key,placed(3));
            for (auto key : {"placedTrap1","placedTrap2"}) result.set(key,placed(2));
        }
        return result;
    }
    if (piece.mine) {
        const auto& m = *piece.mine;
        using enum jigsaw::Excavation;
        const int bearing = static_cast<int>(piece.rotation);
        result.set("id",Tag::string(piece.element->location));
        result.set("GD",Tag::int_(static_cast<int>(m.depth)));
        result.set("O",Tag::int_(m.kind == chamber || m.kind == crossing ? -1 : bearing));
        result.set("MST",Tag::int_(m.mesa ? 1 : 0));
        if (m.kind == chamber) {
            auto& gaps = result.set("Entrances",Tag::list(TagType::int_array));
            for (const auto& [a,b] : *m.entrances)
                gaps.push(Tag::int_array({a.x,a.y,a.z,b.x,b.y,b.z}));
        } else if (m.kind == crossing) {
            result.set("tf",Tag::boolean(m.raised));
            result.set("D",Tag::int_(bearing));
        } else if (m.kind == passage) {
            result.set("hr",Tag::boolean(m.rail));
            result.set("sc",Tag::boolean(m.cobweb));
            result.set("hps",Tag::boolean(piece.occupied));
            result.set("Num",Tag::int_(static_cast<int>(m.sections)));
        }
        return result;
    }
    if (piece.stronghold) {
        using enum jigsaw::Passage;
        constexpr const char* doors[]{"OPENING","WOOD_DOOR","GRATES","IRON_DOOR"};
        const auto& [kind,depth,door,detail] = *piece.stronghold;
        result.set("id",Tag::string(piece.element->location));
        result.set("GD",Tag::int_(static_cast<int>(depth)));
        result.set("O",Tag::int_(static_cast<int>(piece.rotation)));
        result.set("EntryDoor",Tag::string(doors[door]));
        switch (kind) {
        case hall:
            result.set("Left",Tag::boolean(detail&1));
            result.set("Right",Tag::boolean(detail&2));
            break;
        case fork:
            result.set("leftLow",Tag::boolean(detail&1));
            result.set("leftHigh",Tag::boolean(detail&2));
            result.set("rightLow",Tag::boolean(detail&4));
            result.set("rightHigh",Tag::boolean(detail&8));
            break;
        case spiral: case entrance: result.set("Source",Tag::boolean(kind == entrance)); break;
        case gateway: result.set("Mob",Tag::boolean(piece.occupied)); break;
        case cache: result.set("Chest",Tag::boolean(piece.occupied)); break;
        case link: result.set("Steps",Tag::int_(static_cast<int>(detail))); break;
        case court: result.set("Type",Tag::int_(static_cast<int>(detail))); break;
        case library: result.set("Tall",Tag::boolean(detail != 0)); break;
        default: break;
        }
        return result;
    }
    if (piece.fortress) {
        const auto& data = *piece.fortress;
        const auto room = static_cast<jigsaw::Gallery>(data.kind);
        result.set("id",Tag::string(piece.element->location));
        result.set("GD",Tag::int_(static_cast<int>(data.depth)));
        result.set("O",Tag::int_(static_cast<int>(piece.rotation)));
        if (room == jigsaw::Gallery::broken) result.set("Seed",Tag::int_(data.erosion));
        if (room == jigsaw::Gallery::throne) result.set("Mob",Tag::boolean(piece.occupied));
        if (room == jigsaw::Gallery::left || room == jigsaw::Gallery::right)
            result.set("Chest",Tag::boolean(data.chest && !piece.occupied));
        return result;
    }
    if (piece.element->hut) {
        result.set("id", Tag::string("minecraft:tesh"));
        result.set("O", Tag::int_(static_cast<int>(piece.rotation)));
        result.set("Width", Tag::int_(7));
        result.set("Height", Tag::int_(7));
        result.set("Depth", Tag::int_(9));
        result.set("HPos", Tag::int_(piece.occupied ? lo.y : -1));
        result.set("Witch", Tag::boolean(piece.occupied));
        result.set("Cat", Tag::boolean(piece.occupied));
        return result;
    }
    if (piece.element->treasure) {
        result.set("O", Tag::int_(-1));
        result.set("id", Tag::string("minecraft:btp"));
        return result;
    }
    if (piece.element->portal) {
        const auto& draw = piece.portal;
        auto properties = Tag::compound();
        properties.set("air_pocket",Tag::boolean(draw.pocket));
        properties.set("cold",Tag::boolean(draw.cold));
        properties.set("mossiness",Tag::float_(draw.setup->moss));
        properties.set("overgrown",Tag::boolean(draw.setup->overgrown));
        properties.set("replace_with_blackstone",Tag::boolean(draw.setup->blackstone));
        properties.set("vines",Tag::boolean(draw.setup->vines));
        result.set("id", Tag::string("minecraft:rupo"));
        result.set("O", Tag::int_(2));
        result.set("Properties", std::move(properties));
        result.set("VerticalPlacement", Tag::string(std::string(jigsaw::portal_mode(draw.setup->placement))));
        result.set("Mirror", Tag::string(draw.mirror ? "FRONT_BACK" : "NONE"));
        result.set("Rotation", Tag::string(names[static_cast<unsigned>(piece.rotation)]));
        result.set("TPX", Tag::int_(piece.origin.x));
        result.set("TPY", Tag::int_(piece.origin.y));
        result.set("TPZ", Tag::int_(piece.origin.z));
        result.set("Template", Tag::string(piece.element->location));
        return result;
    }
    if (piece.element->fossil || piece.element->hull) {
        result.set("O", Tag::int_(2));
        if (piece.element->igloo != jigsaw::IglooPart::none)
            result.set("id", Tag::string("minecraft:iglu"));
        else if (piece.element->ruin) {
            const auto& layer = piece.element->ruin;
            result.set("id", Tag::string("minecraft:orp"));
            result.set("BiomeType", Tag::string(layer.cold ? "COLD" : "WARM"));
            result.set("IsLarge", Tag::boolean(layer.large));
            result.set("Integrity", Tag::float_(layer.integrity));
        } else if (piece.element->hull) {
            result.set("id", Tag::string("minecraft:shipwreck"));
            result.set("isBeached", Tag::boolean(piece.element->beached));
        } else result.set("id", Tag::string("minecraft:nefos"));
        result.set("TPX", Tag::int_(piece.origin.x));
        result.set("TPY", Tag::int_(piece.origin.y));
        result.set("TPZ", Tag::int_(piece.origin.z));
        result.set("Rot", Tag::string(names[static_cast<unsigned>(piece.rotation)]));
        result.set("Template", Tag::string(piece.element->location));
        return result;
    }
    result.set("O", Tag::int_(-1));
    result.set("PosX", Tag::int_(piece.origin.x));
    result.set("PosY", Tag::int_(piece.origin.y));
    result.set("PosZ", Tag::int_(piece.origin.z));
    result.set("ground_level_delta", Tag::int_(piece.ground_level_delta));
    result.set("id", Tag::string("minecraft:jigsaw"));
    auto& links = result.set("junctions", Tag::list(piece.junctions.empty() ? TagType::end : TagType::compound));
    for (const auto& attachment : piece.junctions) {
        auto link = Tag::compound();
        link.set("source_x", Tag::int_(attachment.other.x));
        link.set("source_ground_y", Tag::int_(ground + attachment.ground_adjust));
        link.set("source_z", Tag::int_(attachment.other.z));
        link.set("delta_y", Tag::int_(attachment.delta_y));
        link.set("dest_proj", Tag::string(attachment.destination_follows_surface ? "terrain_matching" : "rigid"));
        links.push(std::move(link));
    }
    if (piece.element->settlement) {
        result.set("pool_element", settlement_element(*piece.element));
        return result;
    }
    auto entry = Tag::compound();
    entry.set("element_type", Tag::string("minecraft:single_pool_element"));
    entry.set("location", Tag::string(piece.element->location));
    if (piece.element->processors) entry.set("processors", Tag::string(piece.element->processors->id));
    else entry.set("processors", Tag::compound()).set("processors", Tag::list(TagType::end));
    if (piece.element->underground && !piece.element->waterlog) result.set("liquid_settings", Tag::string("ignore_waterlogging"));
    entry.set("projection", Tag::string("rigid"));
    result.set("pool_element", std::move(entry));
    result.set("rotation", Tag::string(names[static_cast<unsigned>(piece.rotation)]));
    return result;
}

Tag start(ChunkPos pos, const std::string& name, const jigsaw::Assembly& layout) {
    auto result = Tag::compound();
    result.set("id", Tag::string(name));
    result.set("ChunkX", Tag::int_(pos.x));
    result.set("ChunkZ", Tag::int_(pos.z));
    result.set("references", Tag::int_(0));
    auto& pieces = result.set("Children", Tag::list(TagType::compound));
    for (const auto& piece : layout.pieces) pieces.push(child(piece, layout.ground));
    return result;
}

std::int64_t packed(ChunkPos pos) {
    return std::bit_cast<std::int64_t>((static_cast<std::uint64_t>(pos.z) << 32) | static_cast<std::uint32_t>(pos.x));
}

bool addressable(ChunkPos pos) {
    constexpr auto edge = contracts::world_border / 16;
    return pos.x >= -edge && pos.x < edge && pos.z >= -edge && pos.z < edge;
}

class TemplateProgram final : public StructureProgram, public StructurePlacer {
    VersionBundle version_;
    std::string biome_;
    protocol::Bytes identity_;
    std::vector<gameplay::BlockState> layers_;
    StructureLayout::Handle layout_;
    jigsaw::Catalog catalog_;
    using Plan = std::map<std::string, jigsaw::Assembly>;
    std::shared_ptr<const jigsaw::Sites> sites_;
    DimensionId dimension;
    // A negative reach selects the original post-terrain placement path.
    // Embedded programs inspect already saved starts across the bounded
    // neighbourhood read by their subsequent feature passes.
    int reach_;
    StructureFloor floor_;
    std::size_t allowance_; // assembly steps of one start
    jigsaw::TreasureHeight treasure_height_;
    gameplay::Terrain::Handle mine_stage_;
    bool adapted_{}, huts_{};
    std::shared_ptr<jigsaw::TrialCache> trials_;
    std::shared_ptr<jigsaw::SettlementCache> forts_;
    jigsaw::FlatHolds flat_holds_;
    jigsaw::FlatMines flat_mines_;
    jigsaw::FlatTemple flat_temples_;
    jigsaw::FlatReef flat_reefs_;
    std::shared_ptr<const SkipLog> log_{std::make_shared<SkipLog>()};
    std::shared_ptr<jigsaw::SettlementCache> districts_;
    std::vector<bool> surface_sets_, settlement_sets_, fortress_sets_;
    contracts::WorldShape generated_{};
    BiomeMap biome_map_;
    // One start placed by request, which hides all natural ones.
    struct Only { std::string name; ChunkPos pos; jigsaw::Assembly layout; };
    std::shared_ptr<const Only> only_;
    // The starts of one column, in the order of their sets. Each stage of each
    // column looks at all columns within the radius of the catalog, and nearly
    // all of those have none.
    struct Begun { std::size_t set; std::string name; jigsaw::Assembly layout; };
    using Starts = std::vector<Begun>;
    struct StartCache {
        static constexpr std::size_t budget = std::size_t{16} << 20;
        CachePool pool{budget};
        WeighedCache<const Starts, 64> columns{pool, budget};
        TileCache<std::shared_ptr<const std::vector<ChunkPos>>, 16> around;
    };
    std::shared_ptr<const StartCache> starts_{std::make_shared<const StartCache>()};
    const gameplay::Terrain* terrain() const noexcept { return sites_ ? sites_->terrain() : nullptr; }

    // The start that a member of a set has at its site, if any. The caches know
    // a start by structure and column alone, so a start under other rules, as a
    // command asks for in any biome, must neither read nor fill them.
    std::optional<jigsaw::Assembly> begin(const gameplay::StructureSet::Member& member, jigsaw::Root root, ChunkPos pos,
                                          bool natural = true) const {
        // Every start has the same allowance. A shared one would let the
        // starts around a column decide whether a further one exists, and the
        // answer would differ from one column to the next.
        std::size_t remaining = allowance_;
        const auto& name = member.name;
        // A site where the pack's rules cannot finish has no structure. This
        // depends on the seed, the site and the packs alone, like the start.
        const auto settled = [&](auto make) {
            return [this, &name, pos, make]() -> std::optional<jigsaw::Assembly> {
                try {
                    return make();
                } catch (const std::invalid_argument& e) {
                    (*log_)("structure " + name, pos, e.what());
                    return {};
                }
            };
        };
        if (root.treasure)
            return settled([&] { return jigsaw::treasure_marker(pos, member, root, *sites_, floor_); })();
        auto random = StructureLayout::start_random(layout().seed(), pos);
        const auto keep = [&](const auto& cache, const auto& key, const auto& make) {
            return natural ? cache->select(key, pos, remaining, make) : make();
        };
        if (root.masonry() || root.mine) return keep(forts_,name,settled([&] {
            if (root.mansion)
                return jigsaw::mansion_layout(root,pos,random,member,*sites_,remaining);
            if (root.city)
                return jigsaw::city_layout(root,pos,random,member,*sites_,remaining);
            if (root.monument)
                return jigsaw::monument_layout(root,pos,random,member,sites_.get(),version_.shape(dimension),remaining);
            if (root.temple != jigsaw::Temple::none)
                return jigsaw::temple_marker(root,pos,random,member,sites_.get(),version_.shape(dimension),layout().seed());
            if (root.mine)
                return jigsaw::mine_layout(root,pos,random,member,sites_.get(),version_.shape(dimension),remaining);
            if (root.stronghold)
                return jigsaw::stronghold_layout(root,pos,layout().seed(),member,sites_.get(),version_.shape(dimension),remaining);
            return jigsaw::fortress_layout(root,pos,random,member,*sites_,remaining);
        }));
        if (root.hut) return settled([&] { return jigsaw::hut_marker(pos, member, root, random, *sites_); })();
        if (root.sliced()) return settled([&] {
            return root.ruin ? jigsaw::ruin_marker(pos, member, root, random, *sites_, floor_)
                : root.portal ? jigsaw::portal_marker(pos, member, root, random, *sites_, floor_)
                : root.igloo ? jigsaw::igloo_marker(pos, member, root, random, *sites_)
                : jigsaw::ship_marker(pos, member, root, random, *sites_, floor_);
        })();
        if (root.trial && root.trial->high_origin)
            root.height += random.next_int(*root.trial->high_origin - root.height + 1);
        jigsaw::Site site;
        if (sites_) site = [&](int x, int z) { return sites_->origin(member, root, x, z); };
        const auto assemble = settled([&] {
            if (root.fossil)
                return jigsaw::fossil_piece(version_, catalog_, root, pos, member, random, *sites_, floor_, remaining);
            jigsaw::SocketSurface heights;
            if (sites_ && root.settlement)
                heights = [&](int x, int z) { return sites_->surface(x, z); };
            return jigsaw::assemble(version_, catalog_, root, pos, random, remaining, site, layout().seed(), heights);
        });
        return root.trial ? keep(trials_, root.trial.get(), assemble) :
            root.settlement ? keep(districts_, name, assemble) : assemble();
    }

    std::shared_ptr<const Starts> starts(ChunkPos pos) const {
        if (auto known = starts_->columns.find(pos)) return known;
        static const auto none = std::make_shared<const Starts>();
        Starts found;
        std::size_t bytes{};
        const auto sets = layout().sets();
        for (std::size_t n = 0; n < sets.size(); ++n)
            for (const auto m : layout().attempts(n, pos)) {
                const auto& member = sets[n].members[m];
                const auto it = catalog_.scripts.find(member.name);
                if (it == catalog_.scripts.end() || !it->second.depth) continue;
                auto start = begin(member, it->second, pos);
                if (!start) continue;
                // What a piece refers to belongs to the catalog or is small.
                bytes += sizeof(Begun) + start->pieces.size() * (sizeof(jigsaw::Piece) + 128);
                found.push_back({n, member.name, std::move(*start)});
                break;
            }
        auto result = found.empty() ? none : std::make_shared<const Starts>(std::move(found));
        starts_->columns.keep(pos, result, bytes);
        return result;
    }

    // Filter entire sets. Filtering individual members would let a
    // fortress win a site that was already awarded to a bastion.
    static bool chosen(const std::vector<bool>* selected, std::size_t set) { return !selected || selected->at(set); }

    Plan placements(ChunkPos pos, const std::vector<bool>* selected = nullptr) const {
        Plan result;
        if (only_) {
            const auto sets = layout().sets();
            for (std::size_t n = 0; n < sets.size() && pos == only_->pos; ++n)
                if (chosen(selected, n) && std::ranges::contains(sets[n].members, only_->name, &gameplay::StructureSet::Member::name))
                    result.emplace(only_->name, only_->layout);
            return result;
        }
        const auto all = starts(pos);
        for (const auto& start : *all)
            if (chosen(selected, start.set)) result.emplace(start.name, start.layout);
        return result;
    }

    // Call visit(origin, name, layout) for the starts of all columns within
    // `range` of the target, by X and then Z, and by name in each column.
    template<class Visit>
    void nearby(ChunkPos target, int range, const std::vector<bool>* selected, Visit&& visit) const {
        if (only_) {
            if (std::abs(only_->pos.x - target.x) <= range && std::abs(only_->pos.z - target.z) <= range)
                for (const auto& [name, layout] : placements(only_->pos, selected)) visit(only_->pos, name, layout);
            return;
        }
        const auto origins = starts_->around.get(target, [&] {
            std::vector<ChunkPos> found;
            const int radius = catalog_.radius;
            for (int x = -radius; x <= radius; ++x) for (int z = -radius; z <= radius; ++z) {
                const ChunkPos pos{target.x + x, target.z + z};
                if (addressable(pos) && !starts(pos)->empty()) found.push_back(pos);
            }
            return std::make_shared<const std::vector<ChunkPos>>(std::move(found));
        });
        for (const auto pos : *origins) {
            if (std::abs(pos.x - target.x) > range || std::abs(pos.z - target.z) > range) continue;
            const auto all = starts(pos);
            std::map<std::string_view, const jigsaw::Assembly*> named;
            for (const auto& start : *all) if (chosen(selected, start.set)) named.emplace(start.name, &start.layout);
            for (const auto& [name, layout] : named) visit(pos, name, *layout);
        }
    }

    // Whether a column can hold the pieces of one more start. One that does
    // not fit is left out of the column as a whole.
    bool fits(std::string_view name, ChunkPos pos, const jigsaw::Assembly& layout, ChunkPos target, std::size_t used) const {
        const auto count = std::ranges::count_if(layout.pieces, [&](const auto& piece) { return piece.box.intersects(target); });
        if (static_cast<std::size_t>(count) <= ColumnStructures::max_pieces - used) return true;
        (*log_)("structure " + std::string(name), pos, "too many pieces in one column");
        return false;
    }

    jigsaw::TrialSlices chambers(ChunkPos target, unsigned begin, unsigned end, bool mines) const {
        jigsaw::TrialSlices slices;
        nearby(target, catalog_.radius, nullptr, [&](ChunkPos pos, std::string_view name, const jigsaw::Assembly& layout) {
            const auto& script = catalog_.scripts.at(std::string(name));
            if (!(mines ? script.mine : bool(script.trial)) || !layout.bounds.intersects(target)) return;
            const auto ordinal = mines ? script.order : script.trial->ordinal;
            if (ordinal < begin || ordinal >= end || !fits(name, pos, layout, target, slices.size())) return;
            for (unsigned i = 0; i < layout.pieces.size(); ++i) {
                const auto& piece = layout.pieces[i];
                if (piece.box.intersects(target)) slices.push_back({ordinal, pos, i, piece});
            }
        });
        return slices;
    }

    jigsaw::TrialSlices bridges(ChunkPos target, jigsaw::SurfaceBand band) const {
        jigsaw::TrialSlices slices;
        nearby(target, catalog_.radius, &fortress_sets_, [&](ChunkPos owner, std::string_view key, const jigsaw::Assembly& layout) {
            const auto& root = catalog_.scripts.at(std::string(key));
            if (!root.masonry() || root.stronghold != (band.kind == jigsaw::SurfaceBand::Kind::holds) ||
                (root.temple != jigsaw::Temple::none) != (band.kind == jigsaw::SurfaceBand::Kind::temples) ||
                bool(root.monument) != (band.kind == jigsaw::SurfaceBand::Kind::reefs) ||
                root.city != (band.kind == jigsaw::SurfaceBand::Kind::towers) ||
                bool(root.mansion) != (band.kind == jigsaw::SurfaceBand::Kind::manors) ||
                !band.contains(root) || !layout.bounds.intersects(target) ||
                !fits(key, owner, layout, target, slices.size())) return;
            for (unsigned i = 0; i < layout.pieces.size(); ++i) {
                if (!layout.pieces[i].box.intersects(target)) continue;
                auto piece = layout.pieces[i];
                if (piece.temple) jigsaw::settle_temple(piece);
                slices.push_back({root.order, owner, i, std::move(piece)});
            }
        });
        return slices;
    }

    jigsaw::SettlementSlices districts(ChunkPos target, jigsaw::SurfaceBand band, unsigned stage) const {
        jigsaw::SettlementSlices slices;
        nearby(target, catalog_.radius, &settlement_sets_, [&](ChunkPos pos, std::string_view name, const jigsaw::Assembly& layout) {
            const auto& script = catalog_.scripts.at(std::string(name));
            if (!script.settlement || script.step() != stage || !band.contains(script) || layout.pieces.empty() ||
                !layout.bounds.intersects(target) || !fits(name, pos, layout, target, slices.size())) return;
            const auto& root = layout.pieces.front().box;
            const BlockPos reference{root.low.x + (root.high.x - root.low.x + 1) / 2, root.low.y,
                                     root.low.z + (root.high.z - root.low.z + 1) / 2};
            for (unsigned i = 0; i < layout.pieces.size(); ++i) {
                const auto& piece = layout.pieces[i];
                if (!piece.box.intersects(target)) continue;
                if (!piece.element->settlement) throw std::invalid_argument("invalid settlement slice");
                slices.push_back({script.order, pos, i, piece, reference});
            }
        });
        return slices;
    }

    jigsaw::ShipSlices surface_slices(ChunkPos target, bool ground_cover = false,
                                      jigsaw::SurfaceBand band = {}) const {
        jigsaw::ShipSlices slices;
        if (surface_sets_.empty()) return slices;
        const int range = std::min(catalog_.radius, 5);
        nearby(target, range, &surface_sets_, [&](ChunkPos pos, std::string_view key, const jigsaw::Assembly& item) {
            const std::string name(key);
            const auto& script = catalog_.scripts.at(name);
            const bool cover = script.portal && ground_cover && jigsaw::portal_affects(item.bounds,target);
            if (!script.sliced() || !band.contains(script) || (!cover && !item.bounds.intersects(target))) return;
            const auto ordinal = script.surface_ordinal();
            const auto prior = slices.size();
            for (unsigned i = 0; i < item.pieces.size(); ++i) {
                const auto& piece = item.pieces[i];
                if (!cover && !piece.box.intersects(target)) continue;
                if (slices.size() >= ColumnStructures::max_pieces)
                    throw std::invalid_argument("excessive surface slices");
                slices.push_back({name, ordinal, piece, 0, {}, pos, i});
            }
            // A reference uses the cluster envelope, including
            // columns which fall entirely between the buildings.
            if (script.ruin && slices.size() == prior) {
                if (slices.size() >= ColumnStructures::max_pieces)
                    throw std::invalid_argument("excessive surface references");
                slices.push_back({name, ordinal, item.pieces.front(), 0, {}, pos, 0, true});
            }
        });
        jigsaw::resolve_ships(layout().seed(), target, *sites_, floor_, slices);
        return slices;
    }

    // A slice may have been decorated while its origin was still in
    // carvers. Verify the source height before substituting it in the
    // ordinary full-child comparison. Everything else must still match.
    bool prior_ship(const jigsaw::Piece& piece, int y) const {
        if (!piece.element->hull) return false;
        if (y == jigsaw::ship_marker_y) return true;
        const auto base = jigsaw::ship_height(piece, *sites_, floor_);
        return y <= base && y >= base - (piece.element->beached ? 2 : 0);
    }

    static void set_height(jigsaw::Piece& piece, int y) {
        piece.origin.y = piece.box.low.y = piece.box.high.y = y;
    }

    std::optional<unsigned> burial(ChunkPos pos) const {
        std::optional<unsigned> slot;
        for (const auto& [name, start] : placements(pos)) {
            const auto order = catalog_.scripts.at(name).treasure;
            if (!order) continue;
            // At a shared site the first chest keeps its loot. Each
            // matching start still records the common final height.
            if (!slot || *order < *slot) slot = order;
        }
        return slot;
    }

    static bool reaches(const StructureBox& box, ChunkPos target, int reach) {
        const auto a = chunk_of(box.low), b = chunk_of(box.high);
        return a.x <= target.x + reach && target.x - reach <= b.x &&
               a.z <= target.z + reach && target.z - reach <= b.z;
    }

    bool reaches(const gameplay::StructureStart& record, ChunkPos target, int reach) const {
        if (!record.valid()) return false;
        auto bounds = record.pieces.front().box;
        for (const auto& piece : record.pieces) {
            bounds.low.x = std::min(bounds.low.x, piece.box.low.x);
            bounds.low.z = std::min(bounds.low.z, piece.box.low.z);
            bounds.high.x = std::max(bounds.high.x, piece.box.high.x);
            bounds.high.z = std::max(bounds.high.z, piece.box.high.z);
        }
        const auto script = catalog_.scripts.find(record.id);
        if (script != catalog_.scripts.end()) {
            if (script->second.portal) return jigsaw::portal_affects(bounds,target,reach);
            const int margin = script->second.margin();
            bounds.low.x -= margin;
            bounds.low.z -= margin;
            bounds.high.x += margin;
            bounds.high.z += margin;
        }
        return reaches(bounds, target, reach);
    }

    // A neighbour can predate the current pack. Only continue the saved
    // pieces whose complete geometry and placement metadata are reproducible.
    bool saved_plan(const ColumnStructures& saved, ChunkPos target, Plan& selected,
                    std::size_t& remaining, int reach) const {
        // The staged sampler is pure. A missing start in an old neighbour
        // must not reappear in a tree, ore or structure cell across the edge.
        if (reach >= 0) for (const auto& [id, layout] : selected) {
            const auto& script = catalog_.scripts.at(id);
            if (script.portal ? !jigsaw::portal_affects(layout.bounds,target,reach)
                              : !reaches(layout.bounds,target,reach)) continue;
            const auto* record = saved.start(id);
            if (!record || !reaches(*record, target, reach)) return false;
        }
        std::optional<Tag> index;
        for (const auto& entry : saved.starts()) {
            if (!reaches(entry, target, std::max(0, reach))) continue;
            if (!index) {
                if (saved.bytes().size() > remaining) return false;
                remaining -= saved.bytes().size();
                protocol::Reader input(saved.bytes());
                auto root = protocol::nbt::read_network(input, {64, ColumnStructures::max_bytes, true, 262144, 1024});
                if (!root || input.remaining() || !root->find("starts")) return false;
                index.emplace(std::move(*root));
            }
            const auto p = selected.find(entry.id);
            if (p == selected.end()) return false;
            const auto* stored = index->find("starts")->find(entry.id);
            const auto* list = stored ? stored->find("Children") : nullptr;
            auto& layout = p->second;
            if (!list || list->items().size() != layout.pieces.size()) return false;
            if (catalog_.scripts.at(entry.id).ruin &&
                !jigsaw::valid_ruin_phase(layout, entry, floor_, sites_->terrain()->shape(), remaining))
                return false;
            for (std::size_t i = 0; i < layout.pieces.size(); ++i) {
                auto piece = layout.pieces[i];
                const auto& actual = list->items()[i];
                if (jigsaw::equivalent(child(piece, layout.ground), actual)) continue;
                if (piece.fortress || piece.stronghold || piece.mine) {
                    if (!jigsaw::fortress_device(piece)) return false;
                    piece.occupied = true;
                    if (!jigsaw::equivalent(child(piece,layout.ground),actual)) return false;
                    layout.pieces[i].occupied = true;
                    continue;
                }
                // A neighbour can be either an unplaced marker or a
                // completed treasure whose piece moved at decoration time.
                if (piece.temple) {
                    jigsaw::settle_temple(piece);
                } else if (piece.element->hut) {
                    jigsaw::settle_hut(piece, *sites_);
                } else if (piece.element->igloo != jigsaw::IglooPart::none) {
                    jigsaw::settle_igloo(piece, jigsaw::igloo_height(piece, *sites_));
                } else if (piece.element->hull) {
                    const int y = entry.pieces.at(i).box.low.y;
                    if (!piece.element->ruin && !prior_ship(piece, y)) return false;
                    jigsaw::move_ship(piece, y);
                } else {
                    if (!piece.element->treasure || !treasure_height_) return false;
                    set_height(piece, treasure_height_(chunk_of(piece.origin)));
                }
                if (!jigsaw::equivalent(child(piece, layout.ground), actual)) return false;
            }
        }
        std::erase_if(selected, [&](const auto& e) {
            const auto* record = saved.start(e.first);
            return !record || !reaches(*record, target, 0);
        });
        return true;
    }

public:
    TemplateProgram(const VersionBundle& version, std::string biome, protocol::Bytes identity,
                StructureLayout::Handle layout, jigsaw::Catalog catalog,
                std::vector<gameplay::BlockState> layers,
                std::shared_ptr<const jigsaw::Sites> sites = {}, int reach = -1, StructureFloor floor = {},
                GeneratorRevision revision = GeneratorRevision::original)
        : version_(version), biome_(std::move(biome)), identity_(std::move(identity)),
          layers_(std::move(layers)), layout_(std::move(layout)), catalog_(std::move(catalog)),
          sites_(std::move(sites)), dimension(layout_->dimension()), reach_(reach), floor_(std::move(floor)),
          allowance_(structure_allowance(revision)) {
        if (std::ranges::any_of(catalog_.scripts, [](const auto& entry) { return entry.second.masonry() || entry.second.mine; })) {
            forts_ = std::make_shared<jigsaw::SettlementCache>();
            if (!sites_) flat_holds_ = jigsaw::flat_strongholds(version_,layout_->seed());
            if (!sites_ && std::ranges::any_of(catalog_.scripts, [](const auto& e) { return e.second.mine; }))
                flat_mines_ = jigsaw::flat_mineshafts(version_,layout_->seed(),layers_);
            if (!sites_ && std::ranges::any_of(catalog_.scripts, [](const auto& e) {
                    return e.second.temple != jigsaw::Temple::none;
                })) flat_temples_ = jigsaw::flat_temples(version_,layout_->seed(),layers_);
            if (!sites_ && std::ranges::any_of(catalog_.scripts, [](const auto& e) { return bool(e.second.monument); }))
                flat_reefs_ = jigsaw::flat_monuments(version_,layout_->seed(),layers_);
            for (const auto& set : layout_->sets())
                fortress_sets_.push_back(std::ranges::any_of(set.members, [&](const auto& member) {
                    const auto it = catalog_.scripts.find(member.name);
                    return it != catalog_.scripts.end() && it->second.masonry();
                }));
        }
        if (std::ranges::any_of(catalog_.scripts, [](const auto& entry) { return bool(entry.second.trial); }))
            trials_ = std::make_shared<jigsaw::TrialCache>();
        adapted_ = std::ranges::any_of(catalog_.scripts, [](const auto& entry) { return entry.second.margin() != 0; });
        huts_ = std::ranges::any_of(catalog_.scripts, [](const auto& entry) { return entry.second.hut.has_value(); });
        if (std::ranges::any_of(catalog_.scripts,
                [](const auto& entry) { return entry.second.settlement.has_value(); })) {
            districts_ = std::make_shared<jigsaw::SettlementCache>();
            // A feature may write one tile beyond its owner. A leaf in
            // that tile can read one more to find the closest supporting log.
            for (const auto stage : {4u,7u}) for (const auto& part : jigsaw::surface_bands(catalog_,stage)) {
                if (part.kind == jigsaw::SurfaceBand::Kind::settlements) reach_ += 2;
                else if (part.kind == jigsaw::SurfaceBand::Kind::slices) ++reach_;
            }
            for (const auto& set : layout_->sets())
                settlement_sets_.push_back(std::ranges::any_of(set.members, [&](const auto& member) {
                    const auto it = catalog_.scripts.find(member.name);
                    return it != catalog_.scripts.end() && it->second.settlement.has_value();
                }));
        }
        if (std::ranges::any_of(catalog_.scripts, [](const auto& entry) { return entry.second.sliced(); }))
            for (const auto& set : layout_->sets())
                surface_sets_.push_back(std::ranges::any_of(set.members, [&](const auto& member) {
                    const auto it = catalog_.scripts.find(member.name);
                    return it != catalog_.scripts.end() && it->second.sliced();
                }));
    }

    void bind_live(contracts::WorldShape generated, const BiomeMap& biomes) {
        generated_ = generated;
        biome_map_ = biomes;
    }
    contracts::WorldShape generated() const noexcept override { return generated_; }
    gameplay::BiomeField::Handle biomes() const noexcept override { return terrain() ? terrain()->biomes() : nullptr; }

    Result place_start(std::string_view id, ChunkPos pos, const Live& live, const data::DataPacks& packs) const override {
        using enum gameplay::GenerationFailure;
        const auto script = catalog_.scripts.find(id);
        if (script == catalog_.scripts.end() || !sites_)
            return std::unexpected(gameplay::GenerationError{unsupported, "the structure does not belong to this level"});
        if (!addressable(pos)) return std::unexpected(gameplay::GenerationError{refused, "outside the world"});
        const auto palette = sites_->palette();
        std::vector<std::string> biomes(palette.begin(), palette.end());
        std::ranges::sort(biomes);
        auto layout = begin({std::string(id), 1, std::move(biomes)}, script->second, pos, false);
        if (!layout) return std::unexpected(gameplay::GenerationError{refused, "the structure has no start here"});
        return paint(std::string(id), pos, std::move(*layout), live, packs);
    }

    Result place_pool(const gameplay::JigsawRequest& request, const Live& live,
                  const data::DataPacks& packs) const override {
        using enum gameplay::GenerationFailure;
        if (request.keep_jigsaws)
            return std::unexpected(gameplay::GenerationError{unsupported, "pieces that keep their jigsaw blocks"});
        const auto owner = std::ranges::find_if(catalog_.scripts, [&](const auto& entry) {
            return draws(entry.second, request.pool);
        });
        if (owner == catalog_.scripts.end())
            return std::unexpected(gameplay::GenerationError{unsupported, "no structure of this level draws from the pool"});
        auto root = owner->second;
        root.pool = catalog_.pools.at(request.pool);
        root.depth = static_cast<unsigned>(request.depth);
        root.projected = false;
        // The official servers lay the pieces out from the seed and the column,
        // the same on every run, and farther than any structure of their packs.
        root.max_distance = 128;
        // Every start piece has a ground level one above its lowest layer.
        root.target = {request.target, request.pos.relative(contracts::Direction::down)};
        const auto pos = contracts::chunk_of(request.pos);
        auto remaining = allowance_;
        auto random = StructureLayout::start_random(this->layout().seed(), pos);
        try {
            auto layout = jigsaw::assemble(version_, catalog_, root, pos, random, remaining, {}, this->layout().seed(),
                [this](int x, int z) { return sites_->surface(x, z); });
            if (!layout) return std::unexpected(gameplay::GenerationError{refused, "the pool has no piece with the target"});
            return paint(owner->first, pos, std::move(*layout), live, packs);
        } catch (const std::invalid_argument& error) {
            return std::unexpected(gameplay::GenerationError{refused, error.what()});
        }
    }

    bool matches_terrain(const gameplay::Terrain* source) const noexcept override {
        return source == terrain() || (reach_ >= 0 && source && source->structures().get() == this);
    }

    const StructureLayout& layout() const noexcept override { return *layout_; }

    // A hut is fully contained in its origin column. The saved piece height is authoritative,
    // including after a change to the surface or after recovery in another load order.
    const jigsaw::Hut* hut_at(const ColumnStructures& index, BlockPos pos) const noexcept {
        if (!huts_) return nullptr;
        for (const auto& start : index.starts()) {
            if (start.pieces.size() != 1 || start.pieces.front().id != "minecraft:tesh" ||
                !start.pieces.front().box.contains(pos)) continue;
            const auto it = catalog_.scripts.find(start.id);
            if (it == catalog_.scripts.end() || !it->second.hut) continue;
            const auto& pool = it->second.pool;
            if (pool && !pool->entries.empty()) return pool->entries.front().hut.get();
        }
        return nullptr;
    }

    const gameplay::BiomePopulation::Pool* structure_population(
        const ColumnStructures& index, BlockPos pos, gameplay::BiomePopulation::Category category) const noexcept override {
        const auto* hut = hut_at(index, pos);
        const auto n = static_cast<std::size_t>(category);
        if (!hut || n >= hut->overrides.pools.size()) return nullptr;
        const auto& pool = hut->overrides.pools[n];
        return pool.total > 0 ? &pool : nullptr;
    }

    const gameplay::BiomePopulation::Pool* piece_pool(std::string_view id,
            gameplay::BiomePopulation::Category category) const noexcept override {
        if (!trials_ && !districts_ && !forts_) return nullptr;
        const auto it = catalog_.scripts.find(id);
        if (it == catalog_.scripts.end()) return nullptr;
        if (const auto& script = it->second.monument) {
            const auto pool = script->spawns.find(category);
            return pool == script->spawns.end() ? nullptr : &pool->second;
        }
        if (const auto& fort = it->second.fortress) {
            if (category != gameplay::BiomePopulation::Category::monster || !fort->monsters) return nullptr;
            return &*fort->monsters;
        }
        if (const auto& profile = it->second.settlement) {
            const auto pool = profile->full_pools.find(category);
            return pool == profile->full_pools.end() ? nullptr : &pool->second;
        }
        if (!it->second.trial) return nullptr;
        const auto index = static_cast<unsigned>(category);
        const auto& suppressed = it->second.trial->suppress;
        static const gameplay::BiomePopulation::Pool empty{};
        return index < suppressed.size() && suppressed[index] ? &empty : nullptr;
    }

    bool population_needs_floor() const noexcept override { return bool(forts_); }

    bool population_covers(const gameplay::StructureStart& start, BlockPos p,
                            gameplay::BiomePopulation::Category category, gameplay::BlockState floor) const noexcept override {
        const auto it = catalog_.scripts.find(start.id);
        if (it == catalog_.scripts.end()) return false;
        if (it->second.fortress) {
            if (start.contains(p)) return true;
            // A bridge built by a player can extend the spawnable floor
            // between rooms but cannot extend the enclosing volume.
            const auto wire = gameplay::physics::registry_state_of(floor);
            const auto key = wire ? gameplay::registry::block_of(*wire) : std::nullopt;
            if (!key || gameplay::registry::game_name(*key) != "nether_bricks") return false;
        } else if (!it->second.settlement || !it->second.settlement->full_pools.contains(category)) {
            return start.contains(p);
        }
        if (!start.valid()) return false;
        auto envelope = start.pieces.front().box;
        for (const auto& part : start.pieces) {
            const auto& box = part.box;
            envelope.low.x = std::min(envelope.low.x,box.low.x);
            envelope.low.y = std::min(envelope.low.y,box.low.y);
            envelope.low.z = std::min(envelope.low.z,box.low.z);
            envelope.high.x = std::max(envelope.high.x,box.high.x);
            envelope.high.y = std::max(envelope.high.y,box.high.y);
            envelope.high.z = std::max(envelope.high.z,box.high.z);
        }
        const auto fringe = it->second.margin();
        return p.x >= envelope.low.x-fringe && p.x <= envelope.high.x+fringe &&
               p.y >= envelope.low.y-fringe && p.y <= envelope.high.y+fringe &&
               p.z >= envelope.low.z-fringe && p.z <= envelope.high.z+fringe;
    }

    bool black_cat_site(const ColumnStructures& index, BlockPos pos) const noexcept override {
        const auto* hut = hut_at(index, pos);
        return hut && hut->black_cats;
    }

    bool matches(const VersionBundle& bundle, std::uint64_t seed, DimensionId id) const noexcept override {
        return bundle.rules && bundle.rules->id == portal_rules && version_.id == bundle.id &&
               version_.data_version == bundle.data_version && version_.protocol == bundle.protocol &&
               seed == layout().seed() && id == dimension;
    }

    std::expected<std::vector<std::string>, std::string> predict(ChunkPos pos) const override try {
        if (!addressable(pos)) return std::unexpected("structure source outside world");
        std::vector<std::string> names;
        for (const auto& [key, piece] : placements(pos)) names.push_back(key);
        return names;
    } catch (const std::invalid_argument& e) {
        return std::unexpected(e.what());
    }

    // Whether a member starts does not depend on the others, only whether it
    // is the first to do so. Ask the wanted ones first: the villages that a
    // search passes on its way to another kind need not be assembled.
    std::expected<std::optional<std::string>, std::string> predict_member(
        ChunkPos pos, std::size_t set, const Wanted& wanted) const override try {
        if (only_) return StructureProgram::predict_member(pos, set, wanted);
        if (!addressable(pos)) return std::unexpected("structure source outside world");
        const auto& members = layout().sets()[set].members;
        const auto starts = [&](std::size_t m) {
            const auto it = catalog_.scripts.find(members[m].name);
            return it != catalog_.scripts.end() && it->second.depth && begin(members[m], it->second, pos);
        };
        const auto order = layout().attempts(set, pos);
        for (std::size_t n = 0; n < order.size(); ++n) {
            if (!wanted(members[order[n]].name) || !starts(order[n])) continue;
            for (std::size_t k = 0; k < n; ++k)
                if (!wanted(members[order[k]].name) && starts(order[k])) return std::nullopt;
            return members[order[n]].name;
        }
        return std::nullopt;
    } catch (const std::invalid_argument& e) {
        return std::unexpected(e.what());
    }

    std::span<const std::byte> source_identity() const noexcept override { return identity_; }

    std::expected<gameplay::PendingStructureColumn, std::string> initial(ChunkPos pos) const override try {
        if (!addressable(pos)) return std::unexpected("structure source outside world");
        std::size_t pieces = ColumnStructures::max_pieces;
        auto starts = Tag::compound();
        for (const auto& [name, selected] : placements(pos)) {
            if (selected.pieces.size() > pieces) return std::unexpected("excessive structure pieces");
            pieces -= selected.pieces.size();
            starts.set(name, start(pos, name, selected));
        }
        if (starts.keys().empty()) return std::unexpected("expected a structure origin");
        return jigsaw::initial_column(version_, pos, std::move(starts), dimension);
    } catch (const std::invalid_argument& e) {
        return std::unexpected(e.what());
    }

    bool proposal(ChunkPos pos, const gameplay::PendingStructureColumn& stage) const override {
        return jigsaw::empty_start(version_, dimension, pos, stage);
    }

    std::expected<StructureBirth, std::string> resume(
        ChunkPos pos, const gameplay::PendingStructureColumn& pending, const Existing& existing) const override try {
        // At initialize_light a raw density field no longer describes
        // every decorated cell, object and tick. Keep this stage intact.
        if (adapted_ && pending.status() == "minecraft:carvers")
            return std::unexpected("cannot validate an adapted carvers column against a density survey");
        if (reach_ >= 0 && pending.status() == "minecraft:initialize_light")
            return std::unexpected("cannot validate already decorated structure terrain");
        ColumnStructures prior;
        if ((treasure_height_ || huts_ || forts_ || !surface_sets_.empty()) && !pending.structures().starts().empty()) {
            const auto stage = initial(pos);
            if (!stage) return std::unexpected(stage.error());
            prior = stage->structures();
            if (!surface_sets_.empty()) {
                std::map<std::string, std::int32_t> heights;
                ColumnStructures::IglooHeights sections;
                ColumnStructures::RuinHeights ruins;
                std::size_t budget = 1u << 20;
                for (const auto& [name, item] : placements(pos, &surface_sets_)) {
                    const auto& piece = item.pieces.front();
                    if (!piece.element->hull) continue;
                    const auto* old = pending.structures().start(name);
                    if (piece.element->ruin) {
                        if (!old || !jigsaw::valid_ruin_phase(item, *old, floor_, sites_->terrain()->shape(), budget))
                            return std::unexpected("inconsistent saved ocean ruin layers");
                        auto& levels = ruins[name];
                        for (const auto& part : old->pieces) levels.push_back(part.box.low.y);
                        continue;
                    }
                    if (piece.element->igloo != jigsaw::IglooPart::none) {
                        if (!old || old->pieces.size() != item.pieces.size())
                            return std::unexpected("inconsistent saved igloo section count");
                        auto& levels = sections[name];
                        for (std::size_t i = 0; i < item.pieces.size(); ++i) {
                            const auto y = old->pieces[i].box.low.y;
                            const auto& part = item.pieces[i];
                            if (y != part.origin.y && y != jigsaw::igloo_height(part, *sites_))
                                return std::unexpected("inconsistent saved igloo height");
                            levels.push_back(y);
                        }
                        continue;
                    }
                    if (!old || old->pieces.size() != 1 || !prior_ship(piece, old->pieces.front().box.low.y))
                        return std::unexpected("inconsistent saved shipwreck phase");
                    heights.emplace(name, old->pieces.front().box.low.y);
                }
                if (!ruins.empty()) {
                    auto settled = prior.settle_ruins(version_, ruins);
                    if (!settled) return std::unexpected(settled.error());
                    prior = std::move(*settled);
                }
                if (!sections.empty()) {
                    auto settled = prior.settle_igloos(version_, sections);
                    if (!settled) return std::unexpected(settled.error());
                    prior = std::move(*settled);
                }
                if (!heights.empty()) {
                    auto shifted = prior.shift_ships(version_, heights);
                    if (!shifted) return std::unexpected(shifted.error());
                    prior = std::move(*shifted);
                }
            }
        }
        return jigsaw::continue_column(*this, version_, biome_, pos, pending, existing, layers_, terrain(),
                                        prior ? &prior : nullptr);
    } catch (const std::invalid_argument& e) {
        return std::unexpected(e.what());
    }

    std::expected<StructureBirth, std::string> column(ChunkPos target, const Existing& existing) const override {
        return build(target, existing, {});
    }

    std::expected<StructureBirth, std::string> column_apart(ChunkPos target, const Existing& existing) const override {
        return build(target, existing, {}, {}, true);
    }

    void skipped(ChunkPos pos, std::string_view reason) const noexcept override { (*log_)("structures", pos, reason); }

    void relief(ChunkPos target, const std::function<std::span<double>()>& ground, int bottom) const {
        if (!addressable(target)) throw std::invalid_argument("invalid structure density column");
        struct Bend { ChunkPos origin; const jigsaw::Root* root; jigsaw::Assembly layout; };
        std::vector<Bend> bends;
        nearby(target, catalog_.radius, nullptr, [&](ChunkPos pos, std::string_view name, const jigsaw::Assembly& layout) {
            const auto& root = catalog_.scripts.at(std::string(name));
            if (root.margin() && layout.bounds.intersects(target)) bends.push_back({pos, &root, layout});
        });
        if (bends.empty()) return;
        // Their sums of densities go by Z and then X.
        std::ranges::stable_sort(bends, {}, [](const Bend& bend) { return std::pair{bend.origin.z, bend.origin.x}; });
        const auto density = ground();
        for (const auto& [origin, root, layout] : bends) {
            if (root->buried_hold || (root->trial && root->trial->buried)) {
                jigsaw::settlement_relief(target, density, layout, bottom, jigsaw::Settlement::Relief::bury);
            } else if (root->settlement) {
                jigsaw::settlement_relief(target, density, layout, bottom, root->settlement->relief);
            } else for (const auto& piece : layout.pieces) {
                if (root->trial) {
                    if (reaches(piece.box, target, 1)) jigsaw::encapsulate(target, density, piece.box, bottom);
                } else if (root->fossil) jigsaw::thin_relief(target, density, piece.box, bottom);
            }
        }
    }

    void residents(ChunkPos pos, std::vector<gameplay::Entity>& out, std::int64_t day_time,
                   jigsaw::SurfaceBand band) const {
        auto groups = placements(pos);
        std::map<unsigned, jigsaw::Piece*> by_stage;
        for (auto& [name, item] : groups) {
            if (!band.contains(catalog_.scripts.at(name))) continue;
            if (const auto ordinal = catalog_.scripts.at(name).hut) {
                auto& part = item.pieces.front();
                jigsaw::settle_hut(part, *sites_);
                if (!by_stage.emplace(*ordinal, &part).second)
                    throw std::invalid_argument("duplicate hut decoration order");
            }
        }
        for (const auto& [order, part] : by_stage)
            jigsaw::add_residents(version_, layout().seed(), *part, order, day_time, out);
    }

    gameplay::Terrain::Handle layer(gameplay::Terrain::Handle ground, unsigned stage,
            std::shared_ptr<const TemplateProgram> self, StructureProgram::Handle& index,
            const data::DataPacks& stack, const BiomeMap& biomes) const {
        if (!ground || !ground->matches(version_, layout().seed()) || ground->has_dimensions() ||
            ground->biomes() != terrain()->biomes())
            throw std::invalid_argument("incompatible structure decoration source");
        if (stage == 3) {
            // An external registry can sort chambers on either side of
            // the treasure pass. Rebind its height to that exact input.
            unsigned first = UINT32_MAX, last{};
            for (const auto& [key, script] : catalog_.scripts) if (script.treasure) {
                first = std::min(first, *script.treasure);
                last = std::max(last, *script.treasure);
            }
            // Hold immutable output for the last shaft pass only. Its
            // inputs retain the unbound index, so no sampler owns itself.
            std::shared_ptr<TemplateProgram> bound;
            const auto writable = [&]() -> TemplateProgram& {
                if (!bound) {
                    bound = std::make_shared<TemplateProgram>(*this);
                    index = bound;
                }
                return *bound;
            };
            std::map<unsigned,bool> groups;
            for (const auto& [key,script] : catalog_.scripts) {
                if (!script.trial && !script.mine) continue;
                const auto order = script.mine ? script.order : script.trial->ordinal;
                if (order > first && order < last)
                    throw std::invalid_argument("interleaved underground treasure passes");
                groups.emplace(order,script.mine);
            }
            const auto paint = [&](unsigned begin,unsigned end) {
                auto i = groups.lower_bound(begin);
                while (i != groups.end() && i->first < end) {
                    const auto [lo,mines] = *i;
                    while (i != groups.end() && i->first < end && i->second == mines) ++i;
                    const auto hi = i==groups.end() ? end : std::min(i->first,end);
                    const auto plan = [self,lo,hi,mines](ChunkPos target) {
                        return self->chambers(target,lo,hi,mines);
                    };
                    if (mines) {
                        ground = jigsaw::mineshafts(version_,std::move(ground),biomes,layout().seed(),plan);
                        writable().mine_stage_ = ground;
                    } else ground = jigsaw::trials(version_,layout().seed(),catalog_,std::move(ground),plan);
                }
            };
            paint(0, first);
            if (first == UINT32_MAX) return ground;
            // A newly bound index can read an earlier decoration layer.
            // Leave the original index immutable. It can already be held
            // by the density sampler, so binding it in place would cycle.
            auto overlay = jigsaw::bury(version_, layout().seed(), std::move(ground),
                [self](ChunkPos pos) { return self->burial(pos); });
            writable().treasure_height_ = std::move(overlay.height);
            ground = std::move(overlay.ground);
            paint(last + 1, UINT32_MAX);
            return ground;
        }
        const auto apply = [&](jigsaw::SurfaceBand band) {
            using enum jigsaw::SurfaceBand::Kind;
            if (band.kind == manors) {
                ground = jigsaw::mansions(version_,std::move(ground),biomes,layout().seed(),
                    [self,band](ChunkPos pos) { return self->bridges(pos,band); },catalog_);
                return;
            }
            if (band.kind == towers) {
                ground = jigsaw::cities(version_,std::move(ground),biomes,layout().seed(),
                    [self,band](ChunkPos pos) { return self->bridges(pos,band); },catalog_);
                return;
            }
            if (band.kind == reefs) {
                ground = jigsaw::monuments(version_,std::move(ground),biomes,layout().seed(),
                    [self,band](ChunkPos pos) { return self->bridges(pos,band); });
                return;
            }
            if (band.kind == temples) {
                ground = jigsaw::temples(version_,std::move(ground),biomes,layout().seed(),
                    [self,band](ChunkPos pos) { return self->bridges(pos,band); });
                return;
            }
            if (band.kind == holds) {
                ground = jigsaw::strongholds(version_,std::move(ground),biomes,layout().seed(),
                    [self,band](ChunkPos pos) { return self->bridges(pos,band); });
                return;
            }
            if (band.kind == forts) {
                ground = jigsaw::fortresses(version_,std::move(ground),biomes,layout().seed(),
                    [self,band](ChunkPos pos) { return self->bridges(pos,band); });
                return;
            }
            if (band.kind == settlements) {
                ground = jigsaw::settlements(version_,stack,biomes,layout().seed(),catalog_,std::move(ground),
                    [self, band, stage](ChunkPos pos) { return self->districts(pos,band,stage); },stage);
                return;
            }
            if (band.kind == cells) {
                if (std::ranges::none_of(catalog_.scripts, [stage,band](const auto& entry) {
                    const auto& root = entry.second;
                    return root.step() == stage && !root.sliced() && !root.settlement && !root.masonry() && band.contains(root);
                })) return;
                gameplay::Terrain::InitialEntities actors;
                if (huts_ && stage == 4)
                    actors = [self,band](ChunkPos pos, std::vector<gameplay::Entity>& out, std::int64_t day) {
                        self->residents(pos, out, day, band);
                    };
                auto palette = structure_palette(*ground, catalog_);
                ground = overlay_structures(version_, std::move(ground), std::move(palette),
                    [self, stage, band](ChunkPos target) {
                        return self->build(target, [](ChunkPos) { return std::optional<ColumnStructures>{}; },
                                           stage, band);
                    }, std::move(actors));
                return;
            }
            if (surface_sets_.empty()) return;
            gameplay::Terrain::InitialEntities actors;
            for (const auto& [key, script] : catalog_.scripts) {
                if (!band.contains(script) ||
                    (!script.ruin && (!script.igloo || !script.pool->entries.back().hull->residents))) continue;
                actors = [self,band](ChunkPos pos, std::vector<gameplay::Entity>& out, std::int64_t) {
                    const auto sections = self->surface_slices(pos,false,band);
                    jigsaw::igloo_actors(self->version_, self->layout().seed(), pos, sections, out);
                    jigsaw::ruin_actors(self->version_, self->layout().seed(), pos, sections, out);
                };
                break;
            }
            ground = jigsaw::ships(version_, catalog_, std::move(ground),
                [self,band](ChunkPos pos) { return self->surface_slices(pos,true,band); }, std::move(actors),
                layout().seed());
        };
        if (stage == 4 || stage == 7)
            for (const auto& band : jigsaw::surface_bands(catalog_,stage)) apply(band);
        else apply({});
        return ground;
    }

private:
    // Whether a structure can reach a pool from its first one.
    bool draws(const jigsaw::Root& root, std::string_view name) const {
        const auto wanted = catalog_.pools.find(name);
        if (wanted == catalog_.pools.end() || !root.pool || root.sliced() || root.masonry() || root.fossil ||
            root.treasure || root.hut || root.mine)
            return false;
        std::set<const jigsaw::Pool*> seen{root.pool.get()};
        std::vector<const jigsaw::Pool*> open{root.pool.get()};
        const auto visit = [&](const std::string& id) {
            const auto next = catalog_.pools.find(id);
            if (next != catalog_.pools.end() && seen.insert(next->second.get()).second) open.push_back(next->second.get());
        };
        while (!open.empty()) {
            const auto* pool = open.back();
            open.pop_back();
            visit(pool->fallback);
            for (const auto& entry : pool->entries)
                if (entry.geometry) for (const auto& socket : entry.geometry->connectors()) visit(socket.pool);
        }
        return seen.contains(wanted->second.get());
    }

    Result paint(std::string name, ChunkPos pos, jigsaw::Assembly layout, const Live& live, const data::DataPacks& packs) const {
        const auto step = catalog_.scripts.at(name).step();
        auto forced = std::make_shared<TemplateProgram>(*this);
        const auto bounds = layout.bounds;
        forced->only_ = std::make_shared<const Only>(std::move(name), pos, std::move(layout));
        StructureProgram::Handle index;
        const std::shared_ptr<const TemplateProgram> self = forced;
        return Painted{bounds, self->layer(live(bounds), step, self, index, packs, biome_map_)};
    }

    std::expected<StructureBirth, std::string> build(
        ChunkPos target, const Existing& existing, std::optional<unsigned> render,
        jigsaw::SurfaceBand band = {}, bool apart = false) const try {
        if (!addressable(target) || !existing || existing(target))
            return std::unexpected("structure target unavailable or already saved");
        StructureBirth result;
        // In a live column the writes have already been staged. Check
        // overlaps within each step without banning a later replacement.
        decltype(result.writes) underground;
        std::optional<gameplay::Terrain::Cells> excavated;
        // On a flat profile there is no earlier terrain pass. Preserve
        // the registry order of authored templates relative to masonry.
        struct FlatStep {
            decltype(result.writes) cells;
            jigsaw::TrialSlices rooms;
        };
        std::map<unsigned,FlatStep> flat;
        auto starts = Tag::compound();
        std::map<std::string, std::vector<std::int64_t>> references;
        const auto slices = render ? jigsaw::ShipSlices{} : surface_slices(target);
        std::map<std::pair<ChunkPos, std::string>, std::vector<const jigsaw::ShipSlice*>> clipped;
        for (const auto& slice : slices) {
            auto& pieces = clipped[{slice.owner, slice.id}];
            if (pieces.empty()) references[slice.id].push_back(packed(slice.owner));
            if (!slice.reference_only) pieces.push_back(&slice);
        }
        std::size_t bytes = 16u << 20, cells = 1u << 20;
        std::size_t pieces = ColumnStructures::max_pieces;
        constexpr auto radius = ColumnStructures::radius;
        const auto span = radius + (render ? 0 : std::max(reach_, 0));
        struct Neighbour { ChunkPos origin; std::optional<ColumnStructures> prior; Plan chosen; };
        std::vector<Neighbour> neighbours;
        jigsaw::TrialSlices shafts;
        for (int z = -span; z <= span; ++z) for (int x = -span; x <= span; ++x) {
            const ChunkPos pos{target.x + x, target.z + z};
            if (!addressable(pos)) continue;
            const auto saved = existing(pos);
            const int distance = std::max(std::abs(x), std::abs(z));
            if (!saved && distance > catalog_.radius) continue;
            if (saved && saved->starts().empty() &&
                (reach_ < 0 || distance > catalog_.radius + reach_)) continue;
            auto plan = placements(pos);
            if (saved && !saved_plan(*saved, target, plan, bytes, reach_)) {
                if (!apart) return std::unexpected("cannot continue saved structure into an adjacent column");
                plan.clear();
            }
            if (distance > radius || plan.empty()) continue;
            // A flat substrate has no precomputed decoration stage. Collect
            // only validated starts, in particular respecting an old empty
            // neighbour, before recording any spider-cage completion flag.
            if (flat_mines_) for (const auto& [key, assembly] : plan) {
                const auto& script = catalog_.scripts.at(key);
                if (!script.mine || !assembly.bounds.intersects(target)) continue;
                for (unsigned i=0; i<assembly.pieces.size(); ++i) {
                    const auto& part = assembly.pieces[i];
                    if (!part.box.intersects(target)) continue;
                    if (shafts.size() >= ColumnStructures::max_pieces)
                        return std::unexpected("too many flat mine pieces");
                    shafts.push_back({script.order,pos,i,part});
                }
            }
            neighbours.push_back({pos,saved,std::move(plan)});
        }
        if (!shafts.empty()) flat_mines_(target,shafts,result);
        for (auto& [pos,saved,plan] : neighbours) {
            if (!render && forts_) {
                for (auto& [id,layout] : plan) {
                    const auto& root = catalog_.scripts.at(id);
                    if ((!root.masonry() && !root.mine) || !layout.bounds.intersects(target)) continue;
                    for (std::size_t i=0; i<layout.pieces.size(); ++i) {
                        auto& piece = layout.pieces[i];
                        if (piece.temple) {
                            if (target == pos) jigsaw::settle_temple(piece);
                            continue;
                        }
                        if (piece.occupied) continue;
                        const auto placement = jigsaw::fortress_device(piece);
                        if (!placement || chunk_of(*placement)!=target) continue;
                        if (piece.mine && flat_mines_) {
                            bool found{};
                            for (int offset=1; offset<=3; ++offset) {
                                const auto at = jigsaw::fortress_point(piece,1,0,offset);
                                const auto box = result.objects.find(at);
                                if (box != result.objects.end() && box->second.mob == contracts::SpawnerMob::cave_spider)
                                    found = true;
                            }
                            if (!found) continue;
                        }
                        if (piece.mine && mine_stage_) {
                            // Fluid may have vetoed the corridor. Only
                            // publish hps if this pass installed the cage.
                            if (!excavated) excavated = mine_stage_->column(target);
                            bool found{};
                            for (int offset=1; offset<=3; ++offset) {
                                const auto at = jigsaw::fortress_point(piece,1,0,offset);
                                if (chunk_of(at)!=target) continue;
                                const int cell = (at.y-mine_stage_->shape().min_y)*256+(at.z&15)*16+(at.x&15);
                                const auto block = mine_stage_->palette()[excavated->at(cell)];
                                found |= gameplay::is_passive_spawner(block);
                            }
                            if (!found) continue;
                        }
                        piece.occupied = true;
                        if (saved) {
                            auto& change = result.adjustments[pos];
                            change.before = *saved;
                            change.devices[id].push_back(i);
                        }
                    }
                }
            }
            if (huts_ && pos == target && (!render || *render == 4)) {
                for (auto& [name,item] : plan) if (catalog_.scripts.at(name).hut) {
                    auto& part = item.pieces.front();
                    jigsaw::settle_hut(part, *sites_);
                    item.bounds = part.box;
                }
            }
            if (!render && pos == target && treasure_height_) {
                for (auto& [name, item] : plan) if (catalog_.scripts.at(name).treasure) {
                    set_height(item.pieces.front(), treasure_height_(pos));
                    item.bounds = item.pieces.front().box;
                }
            }
            if (!render && !surface_sets_.empty()) {
                for (auto& [key, item] : plan) {
                    const auto& script = catalog_.scripts.at(key);
                    if (!script.sliced() || !item.bounds.intersects(target)) continue;
                    const auto it = clipped.find({pos, key});
                    if (it == clipped.end()) return std::unexpected("missing surface template slice");
                    for (const auto* part : it->second) item.pieces.at(part->section) = part->piece;
                    if (!saved) continue;
                    const auto* old = saved->start(key);
                    if (!old || old->pieces.size() != item.pieces.size())
                        return std::unexpected("missing saved surface template");
                    if (script.igloo || script.ruin) {
                        std::vector<std::int32_t> heights;
                        for (const auto& part : old->pieces) heights.push_back(part.box.low.y);
                        bool changed{};
                        for (const auto* part : it->second) {
                            auto& y = heights.at(part->section);
                            changed |= y != part->piece.box.low.y;
                            y = part->piece.box.low.y;
                        }
                        if (changed) {
                            auto& change = result.adjustments[pos];
                            change.before = *saved;
                            auto& table = script.ruin ? change.ruins : change.igloos;
                            table.emplace(key, std::move(heights));
                        }
                    } else if (old->pieces.front().box.low.y != item.pieces.front().box.low.y) {
                        auto& change = result.adjustments[pos];
                        change.before = *saved;
                        change.heights.emplace(key, item.pieces.front().box.low.y);
                    }
                }
            }
            // A halo in the terrain sampler carries no structure reference.
            // Retain it by the same column identity check as other features.
            // The pending map is reserved for actual inter-column references.
            // One step on its own records no references to surface templates,
            // so with their starts the column would be refused as a whole.
            const bool publish_origin = !saved && pos != target && !(render && biome_map_.revised) &&
                std::ranges::any_of(plan, [&](const auto& item) { return item.second.bounds.intersects(target); });
            auto other = Tag::compound();
            for (const auto& [key, layout] : plan) {
                if (pos == target || publish_origin) {
                    if (layout.pieces.size() > pieces) return std::unexpected("excessive structure pieces in column");
                    pieces -= layout.pieces.size();
                    (publish_origin ? other : starts).set(key, start(pos, key, layout));
                }
                if (!layout.bounds.intersects(target)) continue;
                // Surface template writes and their chest seeds are
                // projected in the reference order recorded above.
                if (catalog_.scripts.at(key).sliced()) continue;
                references[key].push_back(packed(pos));
                const auto step = catalog_.scripts.at(key).step();
                if (flat_reefs_ && catalog_.scripts.at(key).monument) {
                    const auto order = catalog_.scripts.at(key).order;
                    flat[order].rooms.push_back({order,pos,0,layout.pieces.front()});
                    continue;
                }
                if (flat_temples_ && catalog_.scripts.at(key).temple != jigsaw::Temple::none) {
                    const auto order = catalog_.scripts.at(key).order;
                    auto settled = layout.pieces.front();
                    jigsaw::settle_temple(settled);
                    flat[order].rooms.push_back({order,pos,0,std::move(settled)});
                    continue;
                }
                if (flat_holds_ && catalog_.scripts.at(key).stronghold) {
                    const auto order = catalog_.scripts.at(key).order;
                    auto& rooms = flat[order].rooms;
                    for (unsigned i=0; i<layout.pieces.size(); ++i) {
                        if (!layout.pieces[i].box.intersects(target)) continue;
                        if (rooms.size() >= ColumnStructures::max_pieces)
                            return std::unexpected("excessive flat stronghold sections");
                        rooms.push_back({order,pos,i,layout.pieces[i]});
                    }
                    continue;
                }
                if (step == 3 || catalog_.scripts.at(key).settlement || catalog_.scripts.at(key).masonry() ||
                    (render && (*render != step || !band.contains(catalog_.scripts.at(key))))) continue;
                if (catalog_.scripts.at(key).hut) {
                    if (render) jigsaw::place_hut(layout.pieces.front(), result, cells);
                    continue;
                }
                auto& writes = flat_holds_ ? flat[catalog_.scripts.at(key).order].cells :
                               !render && step == 7 ? underground : result.writes;
                for (const auto& piece : layout.pieces) {
                    if (!piece.box.intersects(target)) continue;
                    if (piece.element->geometry->cell_count() > cells)
                        return std::unexpected("excessive structure cells in a column");
                    cells -= piece.element->geometry->cell_count();
                    const auto placed = piece.element->geometry->place(version_, dimension, piece.origin,
                                                                       piece.rotation, TemplateMirror::none);
                    if (!placed) return std::unexpected(placed.error());
                    for (const auto& edit : *placed) {
                        if (chunk_of(edit.pos) != target) continue;
                        const auto block = gameplay::BlockState::decode(edit.state);
                        if (!block) return std::unexpected("invalid structure state");
                        if (piece.element->fossil && block->is_air()) continue;
                        const auto [it, inserted] = writes.emplace(edit.pos, *block);
                        if (!inserted && it->second != *block)
                            return std::unexpected("ambiguous structure placement order");
                    }
                }
            }
            // Preserve the complete starts at each referenced origin, even
            // siblings that do not reach this column, without a load ticket.
            if (publish_origin) {
                auto partial = jigsaw::initial_column(version_, pos, std::move(other), dimension);
                if (!partial) return std::unexpected(partial.error());
                if (partial->bytes().size() > bytes) return std::unexpected("excessive neighbouring start data");
                bytes -= partial->bytes().size();
                result.origins.emplace(pos, std::move(*partial));
            }
        }
        if (references.empty() && starts.keys().empty()) return result;
        for (auto& [ordinal, pass] : flat) {
            if (!pass.rooms.empty()) {
                if (pass.rooms.front().piece.reef) flat_reefs_(target,pass.rooms,result);
                else if (pass.rooms.front().piece.temple) flat_temples_(target,pass.rooms,result);
                else flat_holds_(target,layers_,pass.rooms,result);
            }
            for (const auto& [pos,cell] : pass.cells) {
                result.objects.erase(pos);
                result.writes.insert_or_assign(pos,cell);
            }
        }
        auto root = Tag::compound();
        auto& refs = root.set("References", Tag::compound());
        for (auto& [name, origins] : references)
            refs.set(name, Tag::long_array(std::move(origins)));
        root.set("starts", std::move(starts));
        protocol::Writer bytes_out;
        protocol::nbt::write_network(bytes_out, root);
        const auto data = bytes_out.take();
        auto index = ColumnStructures::read(version_, dimension, target, data);
        if (!index) return std::unexpected(index.error());
        result.index = std::move(*index);
        if (!result.accepts(version_, dimension, target))
            return std::unexpected("structure pass cannot own these cells");
        // The earlier sampler placed these cells in their own step.
        // Reapplying them here would erase decorations and restore removed
        // block entities. The engine still publishes the real references.
        if (reach_ >= 0 && !render) result.writes.clear();
        return result;
    } catch (const std::invalid_argument& e) {
        return std::unexpected(e.what());
    }
};
} // namespace

std::expected<gameplay::StructureProgram::Handle, std::string> flat_structure_program(
    const contracts::VersionBundle& version, std::uint64_t seed, const data::DataPacks& packs,
    const std::string& biome, int surface, std::span<const std::string> sets,
    std::span<const gameplay::FlatLayer> layers, GeneratorRevision revision) {
    if (!version.rules || version.rules->id != contracts::portal_rules ||
        surface < version.world.min_y || surface > version.world.min_y + version.world.height)
        return std::unexpected("invalid flat structure source");
    std::vector<gameplay::BlockState> rows;
    if (!layers.empty()) {
        auto flat = gameplay::expand_flat_layers(version, layers);
        if (!flat || static_cast<int>(flat->size()) != surface - version.world.min_y)
            return std::unexpected("the supplied layers do not match the structure surface");
        rows = std::move(*flat);
    }
    const auto field = [name = std::string(biome)](int, int, int) -> std::string_view { return name; };
    const auto registered = compile_structure_registry(packs, seed, contracts::DimensionId::overworld,
                                                       std::span{&biome, 1}, field, sets, {.seed = 0, .fixed_biome = true});
    if (!registered) return std::unexpected(registered.error());
    try {
        auto catalog = jigsaw::resolve_flat(version, packs, *registered, biome, surface);
        if (rows.empty() && surface != version.world.min_y &&
            std::ranges::any_of(catalog.scripts, [](const auto& e) { return e.second.mine; }))
            return std::unexpected("flat mineshafts require the actual layers");
        protocol::Writer source;
        // "none" is the fingerprint of an empty stack, which names no source.
        if (!packs.packs().empty()) {
            source.i32(version.protocol).i64(std::bit_cast<std::int64_t>(seed)).string(packs.fingerprint(), 64)
                  .string(biome, contracts::max_storage_id_bytes).i32(surface)
                  .varint(static_cast<std::int32_t>(sets.size()));
            for (const auto& key : sets) source.string(key, contracts::max_storage_id_bytes);
        }
        return std::make_shared<const TemplateProgram>(version, biome, source.take(), registered->layout,
                                                   std::move(catalog), std::move(rows),
                                                   std::shared_ptr<const jigsaw::Sites>{}, -1, StructureFloor{}, revision);
    } catch (const std::invalid_argument& e) {
        return std::unexpected(e.what());
    }
}

std::expected<gameplay::StructureProgram::Handle, std::string> spatial_structure_program(
    const contracts::VersionBundle& version, std::uint64_t seed, const data::DataPacks& packs,
    std::shared_ptr<const gameplay::Terrain> root, contracts::DimensionId level, GeneratorRevision revision) try {
    if (!version.rules || version.rules->id != contracts::portal_rules || !root || !root->matches(version, seed))
        return std::unexpected("invalid spatial structure source");
    const auto* sets = packs.resources("worldgen/structure_set");
    if (!sets || sets->empty()) return std::unexpected("spatial structures require an explicit set registry");
    auto sites = std::make_shared<const jigsaw::Sites>(std::move(root), level);
    const auto registered = compile_structure_registry(packs, seed, level, sites->palette(),
        [sites](int x, int y, int z) { return sites->biome(x, y, z); }, {}, {.seed = {}, .fixed_biome = sites->fixed()});
    if (!registered) return std::unexpected(registered.error());
    auto catalog = jigsaw::resolve(version, packs, *registered, sites->palette(), std::nullopt);
    if (!catalog.scripts.empty() && !sites->terrain()->structure_survey())
        return std::unexpected("spatial structures require a compatible undecorated noise source");
    // Spatial columns with structure data retain their complete saved
    // records until the omission codec can bind both source identities.
    return std::make_shared<const TemplateProgram>(version, "minecraft:plains", protocol::Bytes{},
        registered->layout, std::move(catalog), std::vector<gameplay::BlockState>{}, std::move(sites),
        -1, StructureFloor{}, revision);
} catch (const std::invalid_argument& e) {
    return std::unexpected(e.what());
}

std::expected<StructureStages, std::string> structure_stages(
    const contracts::VersionBundle& version, std::uint64_t seed, const data::DataPacks& packs,
    contracts::DimensionId level, gameplay::Terrain::Handle survey, contracts::WorldShape noise,
    StructureFloor search, int reach, GeneratorRevision revision, const BiomeMap& biomes) try {
    if (!version.rules || version.rules->id != contracts::portal_rules || !survey ||
        !contracts::valid_dimension(static_cast<std::uint8_t>(level)) || !survey->matches(version, seed) ||
        survey->has_dimensions() || !survey->structure_survey() || reach < 0 || reach > 32 ||
        noise.min_y != version.shape(level).min_y || noise.height <= 0 || noise.height > version.shape(level).height)
        return std::unexpected("invalid staged structure source");
    const auto* sets = packs.resources("worldgen/structure_set");
    if (!sets || sets->empty()) return std::unexpected("spatial structures require an explicit set registry");
    auto sites = std::make_shared<const jigsaw::Sites>(std::move(survey), level, true);
    const auto registered = compile_structure_registry(packs, seed, level, sites->palette(),
        [sites](int x, int y, int z) { return sites->biome(x, y, z); }, {}, {.seed = {}, .fixed_biome = sites->fixed()});
    if (!registered) return std::unexpected(registered.error());
    auto catalog = jigsaw::resolve(version, packs, *registered, sites->palette(), std::nullopt, noise);
    std::array<bool, 11> steps{};
    bool adapted{};
    for (const auto& [name, root] : catalog.scripts) {
        if ((root.fossil || root.treasure || root.sliced()) && !search) return std::unexpected("missing structure survey");
        if (root.hut && (!gameplay::Entity{gameplay::EntityKind::witch}.may_spawn_ground(portal_rules) ||
                         !gameplay::Entity{gameplay::EntityKind::cat}.may_spawn_ground(portal_rules)))
            return std::unexpected("swamp hut residents unavailable for this ruleset");
        steps.at(root.step()) = true;
        adapted |= root.margin() != 0;
    }
    auto program = std::make_shared<TemplateProgram>(version, "minecraft:plains", protocol::Bytes{},
        registered->layout, std::move(catalog), std::vector<gameplay::BlockState>{}, std::move(sites),
        reach, std::move(search), revision);
    program->bind_live(noise, biomes);
    const std::shared_ptr<const TemplateProgram> source = std::move(program);
    StructureStages result{};
    result.index = source;
    if (adapted) result.relief = [source, bottom = noise.min_y](ChunkPos pos, const std::function<std::span<double>()>& density) {
        source->relief(pos, density, bottom);
    };
    for (unsigned i = 0; i < steps.size(); ++i) if (steps[i])
        result.before[i] = [source, i, expected = packs.fingerprint()](
                gameplay::Terrain::Handle ground, StructureProgram::Handle& index,
                const data::DataPacks& stack, const BiomeMap& biomes) {
            if (stack.fingerprint() != expected) throw std::invalid_argument("changed structure feature stack");
            return source->layer(std::move(ground), i, source, index, stack, biomes);
        };
    return result;
} catch (const std::invalid_argument& e) {
    return std::unexpected(e.what());
}

} // namespace circuit::server
