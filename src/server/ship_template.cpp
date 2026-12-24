// SPDX-License-Identifier: AGPL-3.0-only
#include "ship_template.hpp"
#include "structure_settlement.hpp"
#include "structure_material.hpp"
#include "igloo_population.hpp"
#include "structure_json.hpp"
#include "structure_resource.hpp"
#include "nested_argument.hpp"
#include "sign_data.hpp"
#include "wire.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <tuple>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using namespace template_nbt;
using structure_json::bad;
using gameplay::BlockState;
namespace registry = gameplay::registry;

std::string_view string(const Tag& tag, std::string_view key) {
    const auto* value = tag.find(key);
    if (!value || value->type() != TagType::string) bad("expected ship " + std::string(key));
    return value->text();
}

std::string turn(std::string_view face, unsigned quarter) {
    constexpr std::string_view sides[]{"north", "east", "south", "west"};
    for (unsigned i = 0; i < 4; ++i)
        if (face == sides[i]) return std::string(sides[(i + quarter) & 3]);
    return std::string(face);
}

bool interior(std::string_view name) {
    static constexpr std::string_view materials[]{
        "brewing_stand", "chiseled_stone_bricks", "cobweb", "cracked_stone_bricks", "crafting_table",
        "furnace", "ice", "infested_chiseled_stone_bricks", "infested_mossy_stone_bricks",
        "infested_stone_bricks", "iron_bars", "ladder", "mossy_stone_bricks", "polished_andesite",
        "potted_cactus", "redstone_torch", "snow_block", "stone_bricks", "wall_torch", "water_cauldron"};
    return name.ends_with("_wall_sign") || name.ends_with("_bed") || name.ends_with("_carpet") ||
        name.ends_with("_stained_glass") || std::ranges::find(materials, name) != std::end(materials);
}

enum class Purpose { ship, igloo, ruin };

bool ruin_material(std::string_view name) {
    static constexpr std::string_view materials[]{
        "bricks", "chiseled_sandstone", "chiseled_stone_bricks", "cracked_stone_bricks", "cut_sandstone",
        "gravel", "light_blue_terracotta", "magma_block", "mossy_cobblestone", "mossy_stone_bricks",
        "obsidian", "polished_diorite", "polished_granite", "prismarine", "purple_glazed_terracotta",
        "sand", "sandstone", "sea_lantern", "stone_bricks"};
    return std::ranges::find(materials, name) != std::end(materials);
}

Hull::Material material(const VersionBundle& version, const Tag& tag, Purpose purpose) {
    const bool igloo = purpose == Purpose::igloo;
    if (!fields(tag, {"Name", "Properties"})) bad("unknown ship palette field");
    const auto id = string(tag, "Name");
    const auto key = registry::find_block(version.schema.content_release, id);
    if (!key || !id.starts_with("minecraft:")) bad("unknown ship material");
    const auto name = id.substr(10);
    const auto* properties = tag.find("Properties");
    if (properties && properties->type() != TagType::compound) bad("invalid ship properties");
    const auto supplied = properties ? properties->keys().size() : 0;
    if (supplied != registry::properties(registry::block(*key).default_state).size())
        bad("missing ship material property");
    Hull::Material out;
    if (name == "structure_block") {
        if (!properties || string(*properties, "mode") != "data") bad("unsupported ship marker");
        out.marker = true;
        return out;
    }
    if (purpose == Purpose::ruin) {
        if (name == "chest") bad("ocean ruins use a chest marker");
        out.sand = name == "sand";
        out.gravel = name == "gravel";
    }
    if (name == "chest") {
        if (!properties || string(*properties, "type") != "single") bad("unsupported ship chest");
        out.chest = true;
    } else if (name != "air" && name != "gold_block" && name != "diamond_block" && name != "lapis_block" &&
               name != "stone" && name != "iron_block" && name != "cobblestone" && !name.ends_with("_concrete") &&
               !name.ends_with("_planks") && !name.ends_with("_log") && !name.ends_with("_fence") &&
               !name.ends_with("_door") && !name.ends_with("_trapdoor") && !name.ends_with("_stairs") &&
               !name.ends_with("_slab") && !(igloo && interior(name)) &&
               !(purpose == Purpose::ruin && ruin_material(name)))
        bad("unsupported structure material " + std::string(id));
    for (unsigned i = 0; i < out.states.size(); ++i) {
        std::vector<registry::Property> values;
        if (properties) for (const auto& name : properties->keys()) {
            const auto original = string(*properties, name);
            std::string value(original);
            if (name == "axis" && (i & 1) && (value == "x" || value == "z")) value = value == "x" ? "z" : "x";
            if (name == "facing") value = turn(original, i);
            if (name == "waterlogged") {
                if (value != "false") bad("pre-filled ship material");
                if (i >= 4 && !(id.ends_with("_slab") && string(*properties, "type") == "double")) value = "true";
            }
            values.emplace_back(turn(name, i), std::move(value));
        }
        const auto raw = registry::state_of(*key, values);
        if (!raw) bad("unknown ship material property");
        auto& current = out.states[i];
        current = gameplay::physics::modeled_state_of(*raw).value_or(BlockState::registered(*raw));
        const auto type = registry::block_entity_type(*raw);
        out.object = !out.chest && !type.empty();
        if (gameplay::physics::registry_state_of(current) != raw ||
            (out.chest && current.type() != gameplay::BlockType::chest) ||
            (out.object && (!igloo || (type != "bed" && type != "sign" && type != "furnace" &&
                                        type != "brewing_stand"))))
            bad("invalid structure material projection");
    }
    return out;
}

// The built-in templates write each line as a component with a text field and
// repeat the lines as filtered_messages. Both releases save the placed sign
// with plain lines and without an equal filtered copy.
Tag sign_line(const Tag& line, int protocol) {
    if (line.type() == TagType::compound) {
        const auto* text = line.find("text");
        if (!fields(line, {"text"}) || !text || text->type() != TagType::string) bad("styled structure sign");
        return *text;
    }
    if (line.type() != TagType::string) bad("invalid sign text");
    if (protocol != 769) return line;
    const auto json = auth::Json::parse(line.text(), 2);
    if (!json || json->kind() != auth::Json::Kind::object) return line;
    const auto* text = json->find("text");
    if (!text || text->kind() != auth::Json::Kind::string || json->members().size() != 1) bad("styled structure sign");
    return Tag::string("\"" + json_escape(text->as_string()) + "\"");
}

Tag placed_sign(const Tag& source, int protocol) {
    auto out = source;
    for (const auto side : {"front_text", "back_text"}) {
        const auto* face = source.find(side);
        if (!face || face->type() != TagType::compound) continue;
        const auto lines = [&](const Tag& list) {
            if (list.type() != TagType::list) bad("invalid sign text");
            auto plain = Tag::list(TagType::string);
            for (const auto& line : list.items()) plain.push(sign_line(line, protocol));
            return plain;
        };
        auto settled = Tag::compound();
        for (std::size_t i = 0; i < face->keys().size(); ++i) {
            const auto& key = face->keys()[i];
            if (key == "messages") settled.set(key, lines(face->items()[i]));
            else if (key != "filtered_messages") settled.set(key, face->items()[i]);
        }
        if (const auto* filtered = face->find("filtered_messages")) {
            const auto* messages = settled.find("messages");
            if (!messages || lines(*filtered) != *messages) bad("filtered structure sign");
        }
        out.set(side, std::move(settled));
    }
    return out;
}

std::shared_ptr<const gameplay::BlockEntity> interior_object(
    const VersionBundle& version, const Tag& data, BlockState state, bool allow_stock = false) {
    auto out = std::make_shared<gameplay::BlockEntity>();
    out->kind = state.type();
    const auto type = registry::block_entity_type(*gameplay::physics::registry_state_of(state));
    if (string(data, "id") != "minecraft:" + std::string(type)) bad("wrong igloo object type");
    if (type == "bed") {
        if (!fields(data, {"id"}) || out->kind != gameplay::BlockType::other)
            bad("unsupported bed data");
        protocol::Writer saved;
        protocol::nbt::write_network(saved, data);
        out->saved = Blob(saved.take());
    } else if (type == "sign") {
        if (!fields(data, {"id", "front_text", "back_text", "is_waxed"})) bad("unsupported sign data");
        const auto sign = read_sign_data(placed_sign(data, version.protocol), version.protocol, false);
        if (!sign || !gameplay::is_sign(state)) bad("invalid sign text");
        out->sign = *sign;
    } else if (type == "furnace" || type == "smoker" || type == "blast_furnace") {
        const auto* recipes = data.find("RecipesUsed");
        const auto* items = data.find("Items");
        if (out->kind != gameplay::BlockType::furnace || !fields(data, {"id", "Items", "RecipesUsed",
                "lit_time_remaining", "lit_total_time", "cooking_time_spent", "cooking_total_time"}) ||
            !recipes || !list_of(items, TagType::compound) ||
            (!allow_stock && (!fields(*recipes,{}) || !items->items().empty())))
            bad("unsupported igloo furnace");
        for (const auto key : {"lit_time_remaining", "lit_total_time", "cooking_time_spent", "cooking_total_time"}) {
            const auto* value = data.find(key);
            if (!value || (value->type() != TagType::short_ && value->type() != TagType::int_) ||
                value->integer() < 0 || value->integer() > 32767) bad("invalid igloo furnace timer");
            if (std::string_view(key) == "cooking_total_time")
                out->cook_total = static_cast<std::int32_t>(value->integer());
            else if (value->integer()) bad("active igloo furnace");
        }
        out->slots.resize(3);
        if (allow_stock) furnace_contents(version,data,*out);
    } else if (type == "brewing_stand") {
        const auto* brew = data.find("BrewTime");
        const auto* fuel = data.find("Fuel");
        const auto* items = data.find("Items");
        if (out->kind != gameplay::BlockType::brewing_stand || !fields(data, {"id", "BrewTime", "Fuel", "Items"}) ||
            !brew || brew->type() != TagType::short_ || brew->integer() != 0 ||
            !fuel || fuel->type() != TagType::byte_ || fuel->integer() < 0 || fuel->integer() > 20 ||
            !list_of(items, TagType::compound) || items->items().size() > 5) bad("invalid igloo brewing stand");
        out->lit_time = static_cast<std::int32_t>(fuel->integer());
        out->slots.resize(5);
        const auto* tables = protocol::ContentTables::for_protocol(version.protocol);
        const auto* codec = protocol::ComponentCodec::for_protocol(version.protocol);
        if (!tables || !codec) bad("missing igloo item tables");
        const protocol::ComponentContext context{tables->item_count(), tables->block_count()};
        nested_argument::Components stack{*tables, *codec, context};
        for (const auto& item : items->items()) {
            const auto* index = item.find("Slot");
            if (!fields(item, {"id", "Slot", "count", "components"}) || !index ||
                index->type() != TagType::byte_ || index->integer() < 0 || index->integer() >= 5)
                bad("invalid brewing stand slot");
            auto stripped = Tag::compound();
            for (const auto& name : item.keys()) if (name != "Slot") stripped.set(name, *item.find(name));
            auto value = stack.stack(stripped);
            auto& slot = out->slots[static_cast<std::size_t>(index->integer())];
            if (!value || slot.count) bad("unsupported or duplicate brewing stand item");
            slot = std::move(*value);
        }
    } else bad("unsupported igloo object");
    return out;
}

std::string_view marker_data(const Tag& data) {
    if (!fields(data, {"id", "metadata", "mode", "author", "ignoreEntities", "integrity", "mirror", "name",
            "posX", "posY", "posZ", "powered", "rotation", "seed", "showair", "showboundingbox",
            "sizeX", "sizeY", "sizeZ"}) || string(data, "id") != "minecraft:structure_block" ||
        string(data, "mode") != "DATA") bad("invalid ship marker");
    return string(data, "metadata");
}

std::string marker(const Tag& data, bool igloo) {
    const auto meta = marker_data(data);
    if (igloo) {
        if (meta != "chest") bad("unknown igloo marker name");
        return "minecraft:chests/igloo_chest";
    }
    if (meta != "supply_chest" && meta != "map_chest" && meta != "treasure_chest")
        bad("unknown ship marker name");
    return "minecraft:chests/shipwreck_" + std::string(meta.substr(0, meta.size() - 6));
}

void decode(Hull& hull, const VersionBundle& version, const Tag& root, Purpose purpose) {
    const bool igloo = purpose == Purpose::igloo;
    if (!fields(root, {"DataVersion", "size", "palette", "palettes", "blocks", "entities", "author"}))
        bad("unsupported ship template fields");
    const auto* data = root.find("DataVersion");
    const auto extent = coordinates(root.find("size"));
    if (!data || data->type() != TagType::int_ || data->integer() != version.data_version)
        bad("ship template data version");
    if (!extent || extent->x < 1 || extent->y < 1 || extent->z < 1 ||
        extent->x > 48 || extent->y > 48 || extent->z > 48) bad("unsupported ship extent");
    hull.size = *extent;
    if (const auto* entities = root.find("entities")) {
        if (igloo) hull.residents = read_igloo_population(version, *entities, *extent, igloo_factory);
        else if (!list_of(entities, TagType::compound) || !entities->items().empty()) bad("entities in ship");
    }
    if (root.find("author")) (void)string(root, "author");
    const auto palette = [&](const Tag* list) {
        if (!list_of(list, TagType::compound) || list->items().empty() || list->items().size() > 256)
            bad("empty or excessive ship palette");
        auto& target = hull.palettes.emplace_back();
        for (const auto& value : list->items()) target.push_back(material(version, value, purpose));
        const auto& first = hull.palettes.front();
        if (target.size() != first.size()) bad("incompatible ship palettes");
        for (std::size_t i = 0; i < target.size(); ++i)
            if (target[i].marker != first[i].marker || target[i].chest != first[i].chest)
                bad("ship marker changed across palettes");
    };
    if (const auto* variants = root.find("palettes")) {
        if (purpose != Purpose::ship || root.find("palette") || !list_of(variants, TagType::list) ||
            variants->items().empty() || variants->items().size() > 16) bad("invalid ship palettes");
        for (const auto& pal : variants->items()) palette(&pal);
    } else palette(root.find("palette"));
    const auto* blocks = root.find("blocks");
    if (!list_of(blocks, TagType::compound) || blocks->items().empty() || blocks->items().size() > 32768)
        bad("invalid ship block count");
    std::set<BlockPos> occupied;
    std::map<BlockPos, std::string> loot;
    for (const auto& value : blocks->items()) {
        const auto p = coordinates(value.find("pos"));
        const auto* index = value.find("state");
        if (!fields(value, {"pos", "state", "nbt"}) || !p || !inside(*p, hull.size) || !occupied.emplace(*p).second ||
            !index || index->type() != TagType::int_ || index->integer() < 0 ||
            std::cmp_greater_equal(index->integer(), hull.palettes.front().size())) bad("invalid ship cell");
        const auto entry = static_cast<std::uint16_t>(index->integer());
        const auto& cell = hull.palettes.front()[entry];
        const auto* nbt = value.find("nbt");
        if (cell.marker) {
            if (purpose == Purpose::ruin) {
                if (!nbt) bad("missing ocean ruin marker payload");
                const auto value = marker_data(*nbt);
                if (value != "chest" && value != "drowned") bad("unknown ocean ruin marker");
                hull.cells.push_back({*p, entry, {}, {},
                    value == "chest" ? Hull::Action::chest : Hull::Action::drowned});
                continue;
            }
            if (!nbt || p->y == 0) bad("missing ship marker payload");
            loot.emplace(p->relative(Direction::down), marker(*nbt, igloo));
            // Unlike ship markers, an igloo chest marker carves air.
            if (igloo) hull.cells.push_back({*p, entry, {}});
            continue;
        }
        if (cell.chest) {
            if (!nbt || !fields(*nbt, {"id", "Items"}) || string(*nbt, "id") != "minecraft:chest" ||
                !list_of(nbt->find("Items"), TagType::compound) || !nbt->find("Items")->items().empty())
                bad("unsupported ship chest contents");
        } else if (cell.object) {
            if (!nbt) bad("missing igloo object");
            hull.cells.push_back({*p, entry, {}, interior_object(version, *nbt, cell.states.front())});
            continue;
        } else if (nbt) bad("unhandled structure block entity");
        hull.cells.push_back({*p, entry, {}});
    }
    for (auto& item : hull.cells) if (hull.palettes.front()[item.state].chest) {
        auto source = loot.extract(item.offset);
        if (source.empty()) bad("ship chest without marker");
        item.loot = std::move(source.mapped());
    }
    if (!loot.empty()) bad("ship marker without chest");
    // Marker execution uses the template's local positions, independent
    // of serialized list order, palette selection and horizontal rotation.
    std::ranges::sort(hull.cells, {}, [](const auto& cell) {
        return std::tuple{cell.offset.y, cell.offset.x, cell.offset.z};
    });
}
} // namespace

std::shared_ptr<const Hull> load_hull(const VersionBundle& version, const data::DataPacks& packs,
                                     std::string_view name) {
    auto root = template_nbt::load(version, packs, name, template_nbt::read_root);
    if (!root) bad(root.error());
    auto out = std::make_shared<Hull>();
    decode(*out, version, *root, Purpose::ship);
    return out;
}

std::shared_ptr<const Hull> load_igloo(const VersionBundle& version, const data::DataPacks& packs,
                                       std::string_view name, BlockPos size) {
    auto root = template_nbt::load(version, packs, name, template_nbt::read_root);
    if (!root) bad(root.error());
    if (template_nbt::coordinates(root->find("size")) != size) bad("invalid igloo section extent");
    auto out = std::make_shared<Hull>();
    decode(*out, version, *root, Purpose::igloo);
    return out;
}

std::shared_ptr<const Hull> load_ruin(const VersionBundle& version, const data::DataPacks& packs,
                                      std::string_view name, bool large) {
    auto root = template_nbt::load(version, packs, name, template_nbt::read_root);
    if (!root) bad(root.error());
    const auto expected = large ? BlockPos{16, 16, 16} : BlockPos{6, 7, 7};
    if (template_nbt::coordinates(root->find("size")) != expected) bad("invalid ocean ruin extent");
    auto out = std::make_shared<Hull>();
    decode(*out, version, *root, Purpose::ruin);
    return out;
}
std::shared_ptr<const gameplay::BlockEntity> settlement_interior(
    const VersionBundle& version, const Tag& data, BlockState state) {
    return interior_object(version, data, state, true);
}
} // namespace circuit::server::jigsaw
