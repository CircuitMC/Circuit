// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_fossil.hpp"
#include "structure_fortress.hpp"
#include "structure_stronghold.hpp"
#include "structure_mine.hpp"
#include "structure_temple.hpp"
#include "structure_monument.hpp"
#include "structure_city.hpp"
#include "structure_mansion.hpp"
#include "settlement_catalog.hpp"
#include "structure_hut.hpp"
#include "structure_ruin.hpp"
#include "structure_portal.hpp"
#include "structure_treasure.hpp"
#include "ship_template.hpp"
#include "structure_json.hpp"
#include "structure_trial.hpp"
#include <climits>

namespace circuit::server::jigsaw {
namespace {
using namespace structure_json;
class Pools {
    const contracts::VersionBundle& version_;
    const data::DataPacks& packs_;
    std::map<std::string, std::shared_ptr<const PreparedTemplate>> templates_;
    std::map<std::string, std::shared_ptr<const Pool>> pools_;
    std::map<std::string, std::shared_ptr<const PreparedTemplate>> trial_templates_;
    std::map<std::string, std::shared_ptr<const TrialProcessors>> processors_;
    std::size_t bytes_{16u << 20}, slots_{4096}, cells_{1u << 20};
    int radius_{};
    std::map<const Pool*, unsigned> expanded_;
    std::size_t links_{65536};
    bool checked_empty_{};
    std::map<std::string, std::shared_ptr<const Hull>> hulls_;
    PortalLibrary portals_;
    SettlementLibrary settlements_;

    Root igloo(const StructureRegistry::Definition& definition, unsigned ordinal) {
        fields(definition.body, {"type", "step", "biomes", "spawn_overrides", "terrain_adaptation"});
        if (definition.step != "surface_structures" || definition.adaptation != "none" ||
            !field(definition.body, "spawn_overrides").members().empty()) bad("unsupported igloo placement");
        auto choices = std::make_shared<Pool>();
        const auto load = [&](std::string key, contracts::BlockPos extent, IglooPart role) {
            if (!hulls_.contains(key)) {
                auto hull = load_igloo(version_, packs_, key, extent);
                if (hull->cells.size() > cells_) bad("igloo cell budget exceeded");
                cells_ -= hull->cells.size();
                hulls_.emplace(key, std::move(hull));
            }
            choices->entries.push_back({key, {}, 1, false, false, hulls_.at(key), false, role});
            ++choices->total;
        };
        load("minecraft:igloo/top", {7, 5, 8}, IglooPart::roof);
        load("minecraft:igloo/middle", {3, 3, 3}, IglooPart::shaft);
        load("minecraft:igloo/bottom", {7, 6, 9}, IglooPart::cellar);
        radius_ = std::max(radius_, 1);
        Root result{};
        result.igloo = ordinal;
        result.pool = std::move(choices);
        result.depth = 1;
        return result;
    }

    Root ship(const StructureRegistry::Definition& definition, unsigned ordinal) {
        fields(definition.body, {"type", "step", "biomes", "spawn_overrides", "terrain_adaptation", "is_beached"});
        const auto& choice = field(definition.body, "is_beached");
        if (choice.kind() != Kind::boolean || definition.step != "surface_structures" ||
            definition.adaptation != "none" || !field(definition.body, "spawn_overrides").members().empty())
            bad("unsupported shipwreck placement");
        const bool beach = choice.as_bool();
        auto choices = std::make_shared<Pool>();
        // The two pools share templates but choose different subsets.
        // Preserve the observed draw order, including the shorter list
        // of degraded hulls available to a beached start.
        constexpr std::string_view names[]{"with_mast", "upsidedown_full", "upsidedown_fronthalf",
            "upsidedown_backhalf", "sideways_full", "sideways_fronthalf", "sideways_backhalf",
            "rightsideup_full", "rightsideup_fronthalf", "rightsideup_backhalf"};
        for (const bool degraded : {false, true}) for (const auto name : names) {
            if (beach && (name.starts_with("upsidedown") || (degraded && name.starts_with("sideways")))) continue;
            const auto key = "minecraft:shipwreck/" + std::string(name) + (degraded ? "_degraded" : "");
            if (!hulls_.contains(key)) {
                auto hull = load_hull(version_, packs_, key);
                if (hull->cells.size() > cells_) bad("ship cell budget exceeded");
                cells_ -= hull->cells.size();
                const auto side = std::max(hull->size.x, hull->size.z);
                // Rotation around (4, 15) can add 19 blocks on either axis.
                radius_ = std::max(radius_, (std::max(side + 18, 30) + 15) / 16);
                if (radius_ > gameplay::ColumnStructures::radius) bad("ship outside the reference radius");
                hulls_.emplace(key, std::move(hull));
            }
            choices->entries.push_back({key, {}, 1, false, false, hulls_.at(key), beach});
            ++choices->total;
        }
        Root root{};
        root.ship = ordinal;
        root.pool = std::move(choices);
        root.depth = 1;
        return root;
    }

    std::shared_ptr<const PreparedTemplate> geometry(const std::string& name, bool trial = false) {
        auto& cache = trial ? trial_templates_ : templates_;
        if (const auto it = cache.find(name); it != cache.end()) return it->second;
        auto plan = load_template(version_, packs_, name,
                                  trial ? TemplatePurpose::trial_pool : TemplatePurpose::rigid_pool);
        if (!plan) bad("template " + name + ": " + plan.error());
        if (plan->cell_count() > cells_) bad("template cell budget exceeded");
        cells_ -= plan->cell_count();
        radius_ = std::max(radius_, (std::max(plan->size.x, plan->size.z) + 14) / 16);
        if (radius_ > gameplay::ColumnStructures::radius) bad("template extends beyond the reference radius");
        auto ptr = std::make_shared<const PreparedTemplate>(std::move(*plan));
        cache.emplace(name, ptr);
        return ptr;
    }

    std::shared_ptr<const Pool> pool(const std::string& name, bool trial = false, bool waterlog = false) {
        if (const auto it = pools_.find(name); it != pools_.end()) {
            if (it->second->entries.front().underground != trial || it->second->entries.front().waterlog != waterlog) bad("mixed jigsaw template profiles " + name);
            return it->second;
        }
        const auto source = load(packs_.resources("worldgen/template_pool"), name, bytes_);
        fields(source, {"fallback", "elements"});
        const auto fallback = id(text(field(source, "fallback")));
        if (!trial && fallback != "minecraft:empty") bad("unsupported fallback pool " + name);
        const auto& elements = field(source, "elements");
        if (elements.kind() != Kind::array || elements.items().empty() ||
            elements.items().size() > slots_ || elements.items().size() > 256)
            bad("empty or oversized template pool " + name);
        auto out = std::make_shared<Pool>();
        out->fallback = fallback;
        slots_ -= elements.items().size();
        for (const auto& option : elements.items()) {
            fields(option, {"weight", "element"});
            const auto& element = field(option, "element");
            fields(element, {"element_type", "location", "processors", "projection"});
            const auto weight = integer(field(option, "weight"), 1, 150);
            out->total += weight;
            const auto kind = id(text(field(element, "element_type")));
            if (trial && kind == "minecraft:empty_pool_element") {
                fields(element, {"element_type"});
                auto& empty = out->entries.emplace_back();
                empty.weight = weight;
                empty.underground = true;
                empty.waterlog = waterlog;
                continue;
            }
            if (kind != "minecraft:single_pool_element" ||
                text(field(element, "projection")) != "rigid")
                bad("unsupported template element or projection in " + name);
            const auto& processors = field(element, "processors");
            const auto location = id(text(field(element, "location")));
            Entry entry{location, geometry(location, trial), weight};
            entry.underground = trial;
            entry.waterlog = waterlog;
            if (trial && processors.kind() == Kind::string) {
                const auto key = id(text(processors));
                if (!processors_.contains(key)) {
                    if (processors_.size() >= 64) bad("too many distinct template processor lists");
                    processors_.emplace(key, trial_processors(version_, packs_, key, bytes_));
                }
                entry.processors = processors_.at(key);
            } else {
                if (processors.kind() == Kind::object) fields(processors, {"processors"});
                const auto& list = processors.kind() == Kind::object ? field(processors, "processors") : processors;
                if (list.kind() != Kind::array || !list.items().empty())
                    bad("expected an empty inline template processor list in " + name);
            }
            out->entries.push_back(std::move(entry));
        }
        pools_.emplace(name, out);
        return out;
    }

    void check_empty() {
        const std::string key{"minecraft:empty"};
        if (checked_empty_) return;
        checked_empty_ = true;
        if (const auto* files = packs_.resources("worldgen/template_pool");
            files && files->contains(key)) {
            const auto parsed = load(files, key, bytes_);
            fields(parsed, {"fallback", "elements"});
            const auto& elements = field(parsed, "elements");
            if (id(text(field(parsed, "fallback"))) != key ||
                elements.kind() != Kind::array || !elements.items().empty())
                bad("overridden empty jigsaw pool");
        }
    }

    Root trial(const StructureRegistry::Definition& definition, contracts::WorldShape shape, unsigned ordinal) {
        Root root = trial_settings(definition, shape, ordinal);
        const auto first = id(text(field(definition.body, "start_pool")));
        check_empty();
        std::set<std::string, std::less<>> aliases, scheduled;
        std::vector<std::string> pending;
        const auto enqueue = [&](const std::string& key) {
            if (!links_) bad("excessive underground pool references");
            --links_;
            if (key != "minecraft:empty" && scheduled.emplace(key).second) pending.push_back(key);
        };
        for (const auto& binding : root.trial->bindings) for (const auto& choice : binding.choices)
            for (const auto& [key, target] : choice.targets) {
                aliases.insert(key);
                enqueue(target);
            }
        if (first == "minecraft:empty" || aliases.contains(first)) bad("unsupported aliased start pool");
        enqueue(first);
        // Resolve all alternatives once. Cycles are valid in a connector
        // graph, while alias chains and aliased fallbacks remain unsupported.
        while (!pending.empty()) {
            const auto key = std::move(pending.back());
            pending.pop_back();
            const auto next = pool(key, true, root.trial->buried);
            if (next->total > 4096) bad("excessive underground connector weights");
            if (aliases.contains(next->fallback)) bad("unsupported aliased fallback");
            enqueue(next->fallback);
            for (const auto& entry : next->entries) {
                if (!entry.geometry) continue;
                for (const auto& socket : entry.geometry->connectors()) {
                    if (!aliases.contains(socket.pool)) enqueue(socket.pool);
                    else {
                        if (!links_) bad("excessive underground aliases");
                        --links_;
                    }
                }
            }
        }
        root.pool = pools_.at(first);
        radius_ = gameplay::ColumnStructures::radius;
        return root;
    }

    void visit(const Pool& base, unsigned depth) {
        if (depth <= expanded_[&base]) return;
        expanded_[&base] = depth;
        for (const auto& entry : base.entries) for (const auto& port : entry.geometry->connectors()) {
            if (!links_) bad("excessive jigsaw pool references");
            --links_;
            if (port.pool == "minecraft:empty") {
                check_empty();
                continue;
            }
            const auto next = pool(port.pool);
            if (next->total > 4096) bad("excessive weighted connector candidates");
            visit(*next, depth - 1);
        }
    }

    Root resolve(const StructureRegistry::Definition& definition, const std::string& name,
                 contracts::DimensionId level, std::optional<int> surface) {
        const auto& body = definition.body;
        if (definition.type != "minecraft:jigsaw" || definition.step != "surface_structures" ||
            definition.adaptation != "none" || !field(body, "spawn_overrides").members().empty())
            bad("unsupported structure, decoration step, terrain adaptation or spawns in " + name);
        fields(body, {"type", "biomes", "step", "spawn_overrides", "terrain_adaptation", "start_pool",
                      "size", "start_height", "use_expansion_hack", "project_start_to_heightmap",
                      "max_distance_from_center"});
        const auto& hack = field(body, "use_expansion_hack");
        if (hack.kind() != Kind::boolean || hack.as_bool()) bad("unsupported expansion hack in " + name);
        const auto depth = integer(field(body, "size"), 0, 7);
        const auto distance = integer(field(body, "max_distance_from_center"), 1, 128);
        const auto& anchor = field(body, "start_height");
        fields(anchor, {"absolute"});
        auto height = integer(field(anchor, "absolute"), -2032, 2031);
        if (const auto* projection = body.find("project_start_to_heightmap")) {
            if (text(*projection) != "WORLD_SURFACE_WG") bad("unsupported initial height map in " + name);
            height += surface.value_or(0);
        }
        // A rigid single piece has a ground-level delta of one. The raw
        // start height is the ground anchor, one above its minimum Y.
        --height;
        Root root{pool(id(text(field(body, "start_pool")))), height, static_cast<unsigned>(depth), distance};
        root.projected = !surface && body.find("project_start_to_heightmap");
        visit(*root.pool, root.depth);
        for (const auto& entry : root.pool->entries) {
            if (!entry.geometry->connectors().empty()) {
                const auto shape = entry.geometry->size;
                const auto bound = std::max(shape.x, shape.z) / 2 + distance;
                radius_ = std::max(radius_, std::min(gameplay::ColumnStructures::radius, (bound + 15) / 16));
            }
            if (depth && !root.projected && (!version_.shape(level).contains_y(height) ||
                    !version_.shape(level).contains_y(height + entry.geometry->size.y - 1)))
                bad("structure exceeds available height in " + name);
        }
        return root;
    }

public:
    Pools(const contracts::VersionBundle& bundle, const data::DataPacks& packs)
        : version_(bundle), packs_(packs) {}

    Catalog build(const StructureRegistry& registry, std::span<const std::string> biomes,
                  std::optional<int> surface, std::optional<contracts::WorldShape> noise) {
        Catalog result;
        result.level = registry.layout->dimension();
        std::size_t effort{};
        std::optional<UndergroundOrder> order, above, deep;
        for (const auto& set : registry.layout->sets()) {
            if (!set.active) continue;
            for (const auto& entry : set.members) {
                if (std::ranges::none_of(biomes, [&](const auto& name) { return entry.allows(name); })) continue;
                if (result.scripts.contains(entry.name))
                    bad("a structure has multiple active placements " + entry.name);
                if (result.scripts.size() >= gameplay::ColumnStructures::max_keys)
                    bad("too many active structures");
                const auto& definition = registry.definitions.at(entry.name);
                Root root;
                if (definition.type == "minecraft:jigsaw" && definition.step == "underground_structures") {
                    if (!noise || result.level != contracts::DimensionId::overworld)
                        bad("underground jigsaws require a staged overworld");
                    if (!order) order = underground_order(packs_);
                    const auto ordinal = order->find(entry.name);
                    if (ordinal == order->end()) bad("unknown underground order for " + entry.name);
                    root = trial(definition, *noise, ordinal->second);
                } else if (definition.type == "minecraft:desert_pyramid" || definition.type == "minecraft:jungle_temple") {
                    if ((!noise && !surface) || result.level != contracts::DimensionId::overworld)
                        bad("temples require staged or flat overworld terrain");
                    if (!above) above = surface_order(packs_);
                    const auto ordinal = above->find(entry.name);
                    if (ordinal == above->end()) bad("unknown temple order for " + entry.name);
                    root = temple_settings(definition,ordinal->second,surface.value_or(0));
                    radius_ = std::max(radius_,1);
                } else if (definition.type == "minecraft:woodland_mansion") {
                    if (!noise || result.level != contracts::DimensionId::overworld)
                        bad("mansions require a staged surface");
                    if (!above) above = surface_order(packs_);
                    const auto ordinal = above->find(entry.name);
                    if (ordinal == above->end()) bad("unknown mansion order for " + entry.name);
                    root = mansion_settings(definition,ordinal->second,version_,packs_,cells_);
                    radius_ = std::max(radius_,5);
                } else if (definition.type == "minecraft:end_city") {
                    if (!noise || result.level == contracts::DimensionId::the_nether)
                        bad("end cities require a staged surface");
                    if (!above) above = surface_order(packs_);
                    const auto ordinal = above->find(entry.name);
                    if (ordinal == above->end()) bad("unknown end city order for " + entry.name);
                    root = city_settings(definition,ordinal->second,version_,packs_,cells_);
                    radius_ = gameplay::ColumnStructures::radius;
                } else if (definition.type == "minecraft:ocean_monument") {
                    if ((!noise && !surface) || result.level != contracts::DimensionId::overworld)
                        bad("monument requires overworld terrain");
                    if (!above) above = surface_order(packs_);
                    const auto ordinal = above->find(entry.name);
                    if (ordinal == above->end()) bad("unknown monument order for " + entry.name);
                    root = monument_settings(definition,ordinal->second,packs_,surface ? std::string_view(biomes.front()) : "");
                    radius_ = std::max(radius_,2);
                } else if (definition.type == "minecraft:mineshaft") {
                    if ((!noise && !surface) || result.level != contracts::DimensionId::overworld)
                        bad("mineshafts require staged or flat overworld terrain");
                    if (!order) order = underground_order(packs_);
                    const auto ordinal = order->find(entry.name);
                    if (ordinal == order->end()) bad("unknown mineshaft order for " + entry.name);
                    root = mine_settings(definition,ordinal->second);
                    if (surface) root.height = *surface;
                    radius_ = gameplay::ColumnStructures::radius;
                } else if (definition.type == "minecraft:stronghold") {
                    if ((!noise && !surface) || result.level != contracts::DimensionId::overworld)
                        bad("strongholds require staged or flat overworld terrain");
                    if (!above) above = surface_order(packs_);
                    const auto ordinal = above->find(entry.name);
                    if (ordinal == above->end()) bad("unknown stronghold order for " + entry.name);
                    root = stronghold_settings(definition,ordinal->second);
                    radius_ = gameplay::ColumnStructures::radius;
                } else if (definition.type == "minecraft:fortress") {
                    if (!noise || result.level == contracts::DimensionId::the_end)
                        bad("fortresses require staged overworld or Nether terrain");
                    if (!deep) deep = deep_order(packs_);
                    const auto ordinal = deep->find(entry.name);
                    if (ordinal == deep->end()) bad("unknown fortress order for " + entry.name);
                    root = fortress_settings(definition,ordinal->second);
                    radius_ = gameplay::ColumnStructures::radius;
                } else if (definition.type == "minecraft:jigsaw" && definition.step == "underground_decoration") {
                    if (!noise || result.level != contracts::DimensionId::overworld)
                        bad("deep jigsaws require a staged overworld");
                    check_empty();
                    if (!deep) deep = deep_order(packs_);
                    const auto ordinal = deep->find(entry.name);
                    if (ordinal == deep->end()) bad("unknown deep decoration order for " + entry.name);
                    root = settlement_root(version_,packs_,settlements_,definition,result,ordinal->second,
                                           radius_,bytes_,slots_,cells_,links_);
                    root.order = ordinal->second;
                } else if (noise && settlement_profile(definition,packs_)) {
                    check_empty();
                    if (!above) above = surface_order(packs_);
                    const auto ordinal = above->find(entry.name);
                    if (ordinal == above->end()) bad("unknown settlement order for " + entry.name);
                    root = settlement_root(version_,packs_,settlements_,definition,result,ordinal->second,
                                           radius_,bytes_,slots_,cells_,links_);
                } else if (definition.type == "minecraft:buried_treasure") {
                    if (!noise) bad("buried treasure requires a staged density source");
                    if (!order) order = underground_order(packs_);
                    const auto ordinal = order->find(entry.name);
                    if (ordinal == order->end()) bad("unknown underground order for " + entry.name);
                    root = treasure_settings(definition, ordinal->second);
                } else if (definition.type == "minecraft:swamp_hut") {
                    if (!noise || result.level != contracts::DimensionId::overworld)
                        bad("swamp huts require a staged overworld");
                    if (!above) above = surface_order(packs_);
                    const auto ordinal = above->find(entry.name);
                    if (ordinal == above->end()) bad("unknown hut order for " + entry.name);
                    root = hut_settings(version_, packs_, definition, entry.name, ordinal->second, cells_);
                } else if (definition.type == "minecraft:shipwreck" || definition.type == "minecraft:igloo" ||
                           definition.type == "minecraft:ocean_ruin" || definition.type == "minecraft:ruined_portal") {
                    if (!noise) bad("surface templates require a staged density source");
                    if (!above) above = surface_order(packs_);
                    const auto ordinal = above->find(entry.name);
                    if (ordinal == above->end()) bad("unknown surface order for " + entry.name);
                    if (definition.type == "minecraft:ruined_portal") {
                        root = portal_settings(version_,packs_,definition,ordinal->second,*noise,cells_,portals_);
                        // A reflected piece may shift its centre into the
                        // adjacent column. Allow one more for ground cover.
                        radius_ = std::max(radius_,2);
                    } else if (definition.type == "minecraft:ocean_ruin") {
                        if (result.level != contracts::DimensionId::overworld)
                            bad("ocean ruins require an overworld floor");
                        root = ruin_settings(version_, packs_, definition, ordinal->second, cells_, hulls_);
                        // The furthest possible rotated corner is 36 cells
                        // west of the source column's north-west corner.
                        radius_ = std::max(radius_, 3);
                    } else {
                        root = definition.type == "minecraft:igloo" ? igloo(definition, ordinal->second)
                                                                     : ship(definition, ordinal->second);
                    }
                } else if (definition.type == "minecraft:nether_fossil") {
                    if (!noise) bad("nether fossils require the original density column");
                    root.fossil = fossil_settings(definition, *noise);
                    root.depth = 1;
                    auto choices = std::make_shared<Pool>();
                    for (int n = 1; n <= 14; ++n) {
                        const auto key = "minecraft:nether_fossils/fossil_" + std::to_string(n);
                        const auto piece = geometry(key);
                        if (!piece->connectors().empty()) bad("socket in nether fossil " + key);
                        const auto extent = std::max(piece->size.x, piece->size.z);
                        radius_ = std::max(radius_, (extent + 14 + root.margin()) / 16);
                        if (radius_ > gameplay::ColumnStructures::radius)
                            bad("nether fossil exceeds the reference radius");
                        choices->entries.push_back({key, piece, 1, true});
                        ++choices->total;
                    }
                    root.pool = std::move(choices);
                } else {
                    root = resolve(definition, entry.name, result.level, surface);
                }
                effort += root.pool->entries.size();
                if (effort > 8192) bad("excessive active template alternatives");
                result.scripts.emplace(entry.name, std::move(root));
            }
        }
        result.radius = radius_;
        if (deep) for (auto& [name,script] : result.scripts) if (script.step() == 7) {
            const auto ordinal = deep->find(name);
            if (ordinal == deep->end()) bad("missing deep placement ordinal for " + name);
            script.order = ordinal->second;
        }
        if (above || !settlements_.pools.empty()) {
            if (!above) above = surface_order(packs_);
            for (auto& [name,script] : result.scripts) if (script.step() == 4) {
                const auto ordinal = above->find(name);
                if (ordinal == above->end()) bad("missing mixed surface order for " + name);
                script.order = ordinal->second;
            }
        }
        for (const auto& [key,pool] : pools_)
            if (!result.pools.emplace(key,pool).second) bad("conflicting template profile " + key);
        return result;
    }
};
} // namespace

Catalog resolve(const contracts::VersionBundle& version, const data::DataPacks& packs,
                const StructureRegistry& registry, std::span<const std::string> biomes,
                std::optional<int> flat_surface, std::optional<contracts::WorldShape> noise) {
    return Pools(version, packs).build(registry, biomes, flat_surface, noise);
}

Catalog resolve_flat(const contracts::VersionBundle& version, const data::DataPacks& packs,
                     const StructureRegistry& registry, const std::string& biome, int surface) {
    return resolve(version, packs, registry, std::span{&biome, 1}, surface);
}
} // namespace circuit::server::jigsaw
