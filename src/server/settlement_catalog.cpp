// SPDX-License-Identifier: AGPL-3.0-only
#include "settlement_catalog.hpp"
#include "structure_json.hpp"
#include <circuit/gameplay/world_types.hpp>

namespace circuit::server::jigsaw {
namespace {
using namespace structure_json;
using contracts::VersionBundle;
using contracts::BlockPos;

bool slope(const Json& data) {
    const auto& value = text(field(data,"projection"));
    if (value != "rigid" && value != "terrain_matching") bad("unknown settlement projection");
    return value == "terrain_matching";
}

class Reader {
    const VersionBundle& version_;
    const data::DataPacks& packs_;
    SettlementLibrary& library_;
    std::size_t &bytes_, &slots_, &cells_;

    SettlementElement::Part part(const Json& element, bool projected) {
        fields(element,{"element_type","location","processors","projection"});
        const auto type = id(text(field(element,"element_type")));
        SettlementElement::Part item;
        item.legacy = type == "minecraft:legacy_single_pool_element";
        if ((!item.legacy && type != "minecraft:single_pool_element") || slope(element) != projected)
            bad("unsupported or inconsistent list member");
        item.location = id(text(field(element,"location")));
        auto& source = library_.sources[item.location];
        if (!source) {
            if (library_.sources.size() > 1024) bad("excessive settlement templates");
            source = load_settlement(version_,packs_,item.location,cells_);
        }
        item.source = source;
        const auto& value = field(element,"processors");
        if (value.kind() == Kind::string) {
            item.processors = id(text(value));
            auto& rules = library_.processors[item.processors];
            if (!rules) {
                if (library_.processors.size() > 128) bad("excessive settlement processor lists");
                rules = settlement_rules(version_,packs_,item.processors,bytes_);
            }
            item.rules = rules;
        } else {
            if (value.kind() == Kind::object) fields(value,{"processors"});
            const auto& list = value.kind() == Kind::object ? field(value,"processors") : value;
            if (list.kind() != Kind::array || !list.items().empty()) bad("expected empty or named settlement processors");
        }
        return item;
    }

    Entry parse(const Json& source, int weight) {
        Entry out{};
        out.weight = weight;
        const auto type = id(text(field(source,"element_type")));
        if (type == "minecraft:empty_pool_element") {
            fields(source,{"element_type"});
            return out;
        }
        auto element = std::make_shared<SettlementElement>();
        out.follows_surface = slope(source);
        BlockPos size{1,1,1};
        std::vector<TemplateConnector> sockets;
        if (type == "minecraft:feature_pool_element") {
            fields(source,{"element_type","projection","feature"});
            element->feature = id(text(field(source,"feature")));
            if (out.follows_surface) bad("unsupported terrain-matching feature");
            library_.features.insert(element->feature);
            if (library_.features.size() > 64) bad("excessive settlement features");
            sockets.push_back({{},5,"minecraft:bottom","minecraft:empty","minecraft:empty",0,0,3,true});
        } else {
            if (type == "minecraft:list_pool_element") {
                fields(source,{"element_type","projection","elements"});
                const auto& children = field(source,"elements");
                if (children.kind() != Kind::array || children.items().empty() ||
                    children.items().size() > std::min<std::size_t>(16,slots_)) bad("invalid settlement list");
                slots_ -= children.items().size();
                element->list = true;
                for (const auto& child : children.items())
                    element->parts.push_back(part(child,out.follows_surface));
            } else element->parts.push_back(part(source,out.follows_surface));
            for (const auto& layer : element->parts) {
                const auto extent = layer.source->size;
                size = {std::max(size.x,extent.x),std::max(size.y,extent.y),std::max(size.z,extent.z)};
            }
            out.location = element->parts.front().location;
            sockets = element->parts.front().source->sockets;
        }
        out.geometry = SettlementElement::frame(version_,size,std::move(sockets));
        out.settlement = std::move(element);
        return out;
    }

public:
    Reader(const VersionBundle& version, const data::DataPacks& packs, SettlementLibrary& library,
           std::size_t& bytes, std::size_t& slots, std::size_t& cells)
        : version_(version), packs_(packs), library_(library), bytes_(bytes), slots_(slots), cells_(cells) {}

    std::shared_ptr<const Pool> read(const std::string& key) {
        const auto source = load(packs_.resources("worldgen/template_pool"),key,bytes_);
        fields(source,{"elements","fallback"});
        const auto& elements = field(source,"elements");
        if (elements.kind() != Kind::array || elements.items().empty() ||
            elements.items().size() > std::min<std::size_t>(256,slots_)) bad("empty or oversized pool " + key);
        slots_ -= elements.items().size();
        auto pool = std::make_shared<Pool>();
        pool->fallback = id(text(field(source,"fallback")));
        for (const auto& option : elements.items()) {
            fields(option,{"element","weight"});
            const int weight = integer(field(option,"weight"),1,150);
            pool->total += weight;
            if (pool->total > 4096) bad("excessive settlement weights");
            pool->entries.push_back(parse(field(option,"element"),weight));
        }
        return pool;
    }
};
} // namespace

bool settlement_profile(const StructureRegistry::Definition& definition, const data::DataPacks& packs) {
    if (definition.type != "minecraft:jigsaw" || definition.step != "surface_structures") return false;
    const auto& body = definition.body;
    const auto* expand = body.find("use_expansion_hack");
    if (definition.adaptation != "none" || (expand && expand->kind() == Kind::boolean && expand->as_bool()))
        return true;
    // Keep the original rigid-only path for unadapted packs. A named
    // processor, legacy element, list or projected template needs a
    // spatial renderer even with no terrain relief.
    const auto key = id(text(field(body,"start_pool")));
    std::size_t bytes = 1u << 20;
    const auto pool = load(packs.resources("worldgen/template_pool"),key,bytes);
    const auto& elements = field(pool,"elements");
    if (elements.kind() != Kind::array || elements.items().size() > 256) bad("invalid starting pool");
    for (const auto& option : elements.items()) {
        const auto& entry = field(option,"element");
        if (id(text(field(entry,"element_type"))) != "minecraft:single_pool_element" || slope(entry) ||
            field(entry,"processors").kind() == Kind::string) return true;
    }
    return false;
}

static void population(Settlement& profile, const Json& overrides) {
    constexpr std::array<std::string_view, static_cast<std::size_t>(Settlement::Category::count)> names{
        "monster","creature","ambient","axolotls","underground_water_creature",
        "water_creature","water_ambient","misc"};
    fields(overrides);
    for (const auto& [key,section] : overrides.members()) {
        fields(section,{"bounding_box","spawns"});
        const auto it = std::ranges::find(names,key);
        const auto& list = field(section,"spawns");
        if (it == names.end() || text(field(section,"bounding_box")) != "full" ||
            list.kind() != Kind::array || list.items().size() > 64) bad("unsupported settlement spawn override");
        auto& pool = profile.full_pools[static_cast<Settlement::Category>(it-names.begin())];
        for (const auto& item : list.items()) {
            fields(item,{"type","weight","minCount","maxCount"});
            const auto type = id(text(field(item,"type")));
            if (key != "monster" || type != "minecraft:pillager") bad("unsupported outpost resident");
            const auto weight = integer(field(item,"weight"),1,65535);
            const auto minimum = integer(field(item,"minCount"),1,64);
            const auto maximum = integer(field(item,"maxCount"),minimum,64);
            pool.total += weight;
            pool.groups.push_back({type,gameplay::EntityKind::pillager,weight,minimum,maximum});
        }
    }
}

Root settlement_root(const VersionBundle& version, const data::DataPacks& packs, SettlementLibrary& library,
                     const StructureRegistry::Definition& definition, Catalog& catalog, unsigned ordinal,
                     int& radius, std::size_t& bytes, std::size_t& slots, std::size_t& cells, std::size_t& links) {
    const auto& spec = definition.body;
    fields(spec,{"type","biomes","step","spawn_overrides","terrain_adaptation","start_pool","size",
                 "start_height","project_start_to_heightmap","max_distance_from_center","use_expansion_hack",
                 "start_jigsaw_name"});
    const auto& expand = field(spec,"use_expansion_hack");
    if (expand.kind() != Kind::boolean) bad("invalid settlement expansion flag");
    Root root{};
    auto& profile = root.settlement.emplace();
    profile.ordinal = ordinal;
    if (definition.step == "underground_decoration") profile.stage = 7;
    if (const auto* anchor = spec.find("start_jigsaw_name")) profile.anchor = id(text(*anchor));
    population(profile,field(spec,"spawn_overrides"));
    profile.expansion = expand.as_bool();
    if (definition.adaptation == "beard_thin") profile.relief = Settlement::Relief::thin;
    else if (definition.adaptation == "beard_box") profile.relief = Settlement::Relief::box;
    else if (definition.adaptation != "none") bad("unsupported settlement terrain adaptation");
    root.depth = static_cast<unsigned>(integer(field(spec,"size"),0,20));
    root.max_distance = integer(field(spec,"max_distance_from_center"),1,128 - root.margin());
    const auto& anchor = field(spec,"start_height");
    fields(anchor,{"absolute"});
    root.height = integer(field(anchor,"absolute"),-2032,2031) - 1;
    if (const auto* map = spec.find("project_start_to_heightmap")) {
        if (text(*map) != "WORLD_SURFACE_WG") bad("unsupported settlement heightmap");
        root.projected = true;
    }
    const auto first = id(text(field(spec,"start_pool")));
    if (first == "minecraft:empty") bad("empty settlement start pool");
    Reader reader(version,packs,library,bytes,slots,cells);
    std::vector<std::string> queue;
    const auto require = [&](const std::string& key) {
        if (!links) bad("too many surface jigsaw references");
        --links;
        if (key != "minecraft:empty" && library.pools.insert(key).second) queue.push_back(key);
    };
    require(first);
    while (!queue.empty()) {
        const auto key = std::move(queue.back());
        queue.pop_back();
        const auto pool = reader.read(key);
        if (!catalog.pools.emplace(key,pool).second) bad("conflicting settlement pool " + key);
        require(pool->fallback);
        for (const auto& entry : pool->entries) if (entry.geometry)
            for (const auto& socket : entry.geometry->connectors()) require(socket.pool);
    }
    root.pool = catalog.pools.at(first);
    for (const auto& entry : root.pool->entries) if (entry.geometry) {
        if (entry.follows_surface || !entry.settlement->feature.empty()) bad("invalid primary settlement element");
        const auto size = entry.geometry->size;
        if (profile.anchor.empty() && !root.projected && (!version.shape(catalog.level).contains_y(root.height) ||
            !version.shape(catalog.level).contains_y(root.height + size.y - 1))) bad("off-map settlement start");
        if (!profile.anchor.empty()) {
            for (const auto& socket : entry.geometry->connectors()) {
                if (socket.name != profile.anchor) continue;
                const auto y = root.height - socket.offset.y;
                if (!root.projected && (!version.shape(catalog.level).contains_y(y) ||
                    !version.shape(catalog.level).contains_y(y + size.y - 1))) bad("off-map named start");
            }
            radius = gameplay::ColumnStructures::radius;
        }
        const auto reach = std::max(size.x,size.z)/2 + root.max_distance + root.margin();
        radius = std::max(radius, std::min(gameplay::ColumnStructures::radius, (reach + 15) / 16));
    }
    return root;
}
} // namespace circuit::server::jigsaw
