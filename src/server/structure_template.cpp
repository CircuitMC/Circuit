// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_template.hpp"
#include "structure_settlement.hpp"
#include "structure_resource.hpp"
#include "structure_material.hpp"
#include <circuit/gameplay/physics.hpp>
#include <tuple>
#include <circuit/evidence/content.hpp>
#include <circuit/contracts/command_storage.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/protocol/nbt.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <zlib.h>

// Java Edition disk schema from minecraft.wiki, "Structure file".
// A missing cell preserves existing terrain, while a cell whose
// palette entry is air clears it.
namespace circuit::server {
namespace template_nbt {
using namespace contracts;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
constexpr std::size_t compressed_limit = 2 << 20, expanded_limit = 4 << 20;

namespace {
std::expected<Tag, std::string> read_tree(std::string_view bytes, std::size_t compressed, std::size_t expanded, std::size_t depth) {
    if (bytes.empty() || bytes.size() > compressed) return std::unexpected("invalid template size");
    z_stream z{};
    if (inflateInit2(&z, MAX_WBITS + 16) != Z_OK) return std::unexpected("cannot start template decoder");
    z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(bytes.data()));
    z.avail_in = static_cast<uInt>(bytes.size());
    // Grows with the content, since most templates are far below the limit.
    std::vector<std::byte> data(std::min<std::size_t>(expanded + 1, 256 << 10));
    int status = Z_OK;
    for (;;) {
        z.next_out = reinterpret_cast<Bytef*>(data.data()) + z.total_out;
        z.avail_out = static_cast<uInt>(data.size() - z.total_out);
        status = inflate(&z, Z_NO_FLUSH);
        if (status != Z_OK || z.avail_out || data.size() > expanded) break;
        data.resize(std::min(expanded + 1, data.size() * 4));
    }
    const std::size_t size = z.total_out;
    const bool exact = z.avail_in == 0;
    inflateEnd(&z);
    if (status != Z_STREAM_END || !exact || size > expanded)
        return std::unexpected("invalid or oversized gzip template");
    protocol::Reader reader(std::span<const std::byte>(data).first(size));
    std::string name;
    auto root = protocol::nbt::read_named(reader, name, {.max_depth = depth, .max_bytes = expanded,
                                                        .reject_duplicate_keys = true, .max_tags = max_template_tags});
    if (!root || reader.remaining() || root->type() != TagType::compound)
        return std::unexpected("invalid structure NBT");
    return std::move(*root);
}
} // namespace

std::expected<Tag, std::string> read_root(std::string_view bytes) {
    return read_tree(bytes, compressed_limit, expanded_limit, 16);
}
std::expected<Tag, std::string> read_saved_root(std::string_view bytes) {
    return read_tree(bytes, max_template_file, max_template_file, protocol::nbt::Limits{}.max_depth);
}

bool fields(const Tag& value, std::initializer_list<std::string_view> keys) {
    return value.type() == TagType::compound && std::ranges::all_of(value.keys(), [&](const auto& k) {
        return std::ranges::find(keys, k) != keys.end();
    });
}
bool list_of(const Tag* list, TagType type) {
    return list && list->type() == TagType::list &&
           (list->element() == type || (list->items().empty() && list->element() == TagType::end));
}
std::optional<BlockPos> coordinates(const Tag* tag) {
    if (!list_of(tag, TagType::int_) || tag->items().size() != 3) return {};
    const auto entry = [&](int i) { return static_cast<std::int32_t>(tag->items()[i].integer()); };
    return BlockPos{entry(0), entry(1), entry(2)};
}
bool inside(BlockPos p, BlockPos size) {
    return p.x >= 0 && p.x < size.x && p.y >= 0 && p.y < size.y && p.z >= 0 && p.z < size.z;
}

} // namespace template_nbt
namespace {
using namespace contracts;
using namespace template_nbt;
namespace registry = gameplay::registry;
constexpr std::size_t write_limit = 32768;
constexpr int side_limit = 48;

struct Transform {
    BlockPos base;
    TemplateRotation turn;
    TemplateMirror mirror;

    // The origin is a placement pivot. Reflected and rotated cells may
    // extend west or north of it, including across the zero coordinate.
    BlockPos apply(BlockPos p) const noexcept {
        if (mirror == TemplateMirror::front_back) p.x = -p.x;
        if (mirror == TemplateMirror::left_right) p.z = -p.z;
        switch (turn) {
        case TemplateRotation::none: break;
        case TemplateRotation::clockwise_90: p = {-p.z, p.y, p.x}; break;
        case TemplateRotation::clockwise_180: p = {-p.x, p.y, -p.z}; break;
        case TemplateRotation::counterclockwise_90: p = {p.z, p.y, -p.x}; break;
        }
        return {base.x + p.x, base.y + p.y, base.z + p.z};
    }
};

struct Cell {
    std::uint32_t state{}, quarter_turn{};
    bool skip{};
    unsigned socket{}; // nonzero denotes one plus the horizontal facing
};

// Accept solid, inert building materials and the axial log family. Do
// not discard block-entity payloads or guess at directional properties.
std::optional<Cell> decode_cell(const Tag& tag, const evidence::ContentMapping& mapping, bool fossils) {
    if (!fields(tag, {"Name", "Properties"})) return {};
    const auto* id = tag.find("Name");
    if (!id || id->type() != TagType::string || !id->text().starts_with("minecraft:")) return {};
    const auto name = std::string_view(id->text()).substr(10);
    const auto* properties = tag.find("Properties");
    const bool axial = name.ends_with("_log") || name.ends_with("_wood") || name.ends_with("_stem") ||
                       name.ends_with("_hyphae") || name == "quartz_pillar" || name == "hay_block" ||
                       (fossils && name == "bone_block");
    const bool overlay = fossils && (name == "coal_ore" || name == "deepslate_coal_ore" ||
                                     name == "diamond_ore" || name == "deepslate_diamond_ore");
    constexpr std::string_view inert[]{
        "air", "structure_void", "stone", "smooth_stone", "cobblestone", "dirt", "obsidian",
        "bricks", "stone_bricks", "mossy_stone_bricks", "polished_andesite", "andesite",
        "granite", "diorite", "deepslate_bricks", "terracotta", "glass", "clay", "netherrack",
        "end_stone", "sandstone", "quartz_block", "gold_block", "iron_block", "diamond_block",
        "emerald_block", "lapis_block", "coal_block", "bedrock"};
    if (!axial && !overlay && std::ranges::find(inert, name) == std::end(inert) && !name.ends_with("_planks") &&
        !name.ends_with("_concrete") && !name.ends_with("_wool") && !name.ends_with("_stained_glass")) return {};
    auto block = registry::find_block(mapping.game_version(), id->text());
    if (!block) return {};
    const auto info = registry::block(*block);
    if (axial) {
        if (!properties || !fields(*properties, {"axis"})) return {};
        const auto* value = properties->find("axis");
        if (!value || value->type() != TagType::string) return {};
        const auto& axis = value->text();
        if (axis != "x" && axis != "y" && axis != "z") return {};
        const auto axial_state = [&](const std::string& direction) {
            const std::array pair{registry::Property{"axis", direction}};
            return registry::state_of(*block, pair);
        };
        const auto base = axial_state(axis);
        const auto turned = axial_state(axis == "y" ? "y" : axis == "x" ? "z" : "x");
        if (!base || !turned || registry::properties(*base).size() != 1) return {};
        return Cell{gameplay::BlockState::registered(*base).raw(), gameplay::BlockState::registered(*turned).raw()};
    }
    if (info.state_count != 1 || (properties && !fields(*properties, {}))) return {};
    if (name == "structure_void") return Cell{0, 0, true};
    auto state = mapping.block(id->text());
    if (!state || state->is_unloaded()) return {};
    return Cell{state->raw(), state->raw()};
}
std::optional<Cell> socket(const Tag& value) {
    if (!fields(value, {"Name", "Properties"})) return {};
    const auto* name = value.find("Name");
    if (!name || name->type() != TagType::string || name->text() != "minecraft:jigsaw") return {};
    const auto* attributes = value.find("Properties");
    if (!attributes || !fields(*attributes, {"orientation"})) return {};
    const auto* direction = attributes->find("orientation");
    if (!direction || direction->type() != TagType::string) return {};
    constexpr std::string_view sides[]{"east_up", "south_up", "west_up", "north_up"};
    for (unsigned face = 0; face < 4; ++face)
        if (direction->text() == sides[face]) return Cell{0, 0, false, face + 1};
    return {};
}

std::optional<std::string_view> port(const Tag& data, TemplateConnector& join, bool spatial) {
    if (!fields(data, {"id", "name", "target", "pool", "joint", "final_state",
                       "selection_priority", "placement_priority"})) return {};
    const auto word = [&](const char* key) -> std::string_view {
        const auto* value = data.find(key);
        if (!value || value->type() != TagType::string) return {};
        return value->text();
    };
    join.rollable = spatial && word("joint") == "rollable";
    if (word("id") != "minecraft:jigsaw" || (!join.rollable && word("joint") != "aligned")) return {};
    const auto resource = [&](const char* key, std::string& out) {
        const auto text = word(key);
        if (text.empty()) return false;
        out = text.find(':') == text.npos ? "minecraft:" + std::string(text) : std::string(text);
        return valid_storage_id(out);
    };
    const auto priority = [&](const char* key, int& value) {
        const auto* source = data.find(key);
        if (!source) return true;
        if (source->type() != TagType::int_) return false;
        value = static_cast<int>(source->integer());
        return true;
    };
    if (!resource("name", join.name) || !resource("target", join.target) || !resource("pool", join.pool) ||
        !priority("selection_priority", join.selection) || !priority("placement_priority", join.placement))
        return {};
    if (word("final_state").empty()) return {};
    return word("final_state");
}

std::optional<Cell> connector(const Tag& data, const evidence::ContentMapping& mapping, TemplateConnector& join) {
    const auto state_name = port(data,join,false);
    if (!state_name) return {};
    std::string final = state_name->contains(':') ? std::string(*state_name) : "minecraft:" + std::string(*state_name);
    if (!valid_storage_id(final)) return {};
    if (final == "minecraft:redstone_block") {
        const auto value = gameplay::blocks::redstone_block().raw();
        return Cell{value, value};
    }
    auto state = Tag::compound();
    state.set("Name", Tag::string(final));
    return decode_cell(state, mapping, true);
}
} // namespace

std::optional<std::string_view> jigsaw::settlement_socket(const Tag& data, TemplateConnector& join) {
    return port(data, join, true);
}

std::shared_ptr<const PreparedTemplate> jigsaw::SettlementElement::frame(
        const VersionBundle& version, BlockPos size, std::vector<TemplateConnector> connectors) {
    if (!version.rules || version.rules->id != portal_rules ||
        size.x < 1 || size.x > side_limit || size.y < 1 || size.y > side_limit ||
        size.z < 1 || size.z > side_limit || connectors.size() > 256)
        throw std::invalid_argument("invalid jigsaw envelope");
    for (const auto& socket : connectors) {
        if (!inside(socket.offset, size) || socket.facing >= 6 ||
            (socket.facing < 4 ? socket.top != 4 : socket.top >= 4))
            throw std::invalid_argument("invalid jigsaw envelope socket");
    }
    PreparedTemplate bounds(size, version.data_version);
    bounds.connectors_ = std::move(connectors);
    bounds.spatial_ = true;
    return std::make_shared<const PreparedTemplate>(std::move(bounds));
}

std::expected<PreparedTemplate, std::string> load_template(
    const VersionBundle& bundle, const data::DataPacks& packs, std::string_view id, TemplatePurpose purpose) {
    return template_nbt::load(bundle, packs, id, [&](std::string_view bytes) {
        return prepare_template(bundle, bytes, purpose);
    });
}

std::expected<PreparedTemplate, std::string> prepare_template(
    const VersionBundle& bundle, std::string_view compressed, TemplatePurpose purpose) {
    const bool trial = purpose == TemplatePurpose::trial_pool;
    if (!trial && purpose != TemplatePurpose::literal && purpose != TemplatePurpose::rigid_pool)
        return std::unexpected("unsupported structure template purpose");
    const auto* mapping = evidence::ContentMapping::for_game_version(bundle.schema.content_release);
    if (!mapping || !bundle.rules || bundle.data_version <= 0 ||
        (trial && (bundle.rules->id != portal_rules || (bundle.protocol != 769 && bundle.protocol != 772))))
        return std::unexpected("template requires a playable version");
    auto root = read_root(compressed);
    if (!root) return std::unexpected(root.error());
    if (!fields(*root, {"DataVersion", "size", "palette", "blocks", "entities", "author"}))
        return std::unexpected("unsupported template fields or multiple palettes");
    const auto* version = root->find("DataVersion");
    if (!version || version->type() != TagType::int_ || version->integer() != bundle.data_version)
        return std::unexpected("template data version does not match this world");
    if (const auto* author = root->find("author"); author && author->type() != TagType::string)
        return std::unexpected("invalid template author");
    const auto* entities = root->find("entities");
    if (entities && (!list_of(entities, TagType::compound) || !entities->items().empty()))
        return std::unexpected("template entities are not supported");
    const auto size = coordinates(root->find("size"));
    if (!size || size->x < 1 || size->y < 1 || size->z < 1 ||
        size->x > side_limit || size->y > side_limit || size->z > side_limit)
        return std::unexpected("unsupported template extent");
    const auto* palette = root->find("palette");
    const auto* cells = root->find("blocks");
    if (!list_of(palette, TagType::compound) || palette->items().empty() || palette->items().size() > 4096 ||
        !list_of(cells, TagType::compound) || cells->items().empty() || cells->items().size() > write_limit)
        return std::unexpected("invalid template palette or block count");
    std::vector<Cell> states;
    states.reserve(palette->items().size());
    std::vector<jigsaw::Material> materials;
    for (const auto& value : palette->items()) {
        if (trial) {
            try {
                materials.push_back(jigsaw::trial_material(bundle,value));
            } catch (const std::invalid_argument& e) {
                return std::unexpected(e.what());
            }
            continue;
        }
        auto state = decode_cell(value, *mapping, bundle.rules->id == portal_rules);
        if (!state && purpose == TemplatePurpose::rigid_pool) state = socket(value);
        if (!state) return std::unexpected("unsupported template palette entry");
        states.push_back(*state);
    }
    PreparedTemplate plan(*size, bundle.data_version);
    plan.spatial_ = trial;
    std::vector<bool> occupied(size->x * size->y * size->z);
    std::vector<unsigned char> bands(trial ? occupied.size() : 0);
    plan.blocks_.reserve(cells->items().size());
    for (const auto& cell : cells->items()) {
        if (!fields(cell, {"pos", "state", "nbt"})) return std::unexpected("unsupported block data in template");
        const auto pos = coordinates(cell.find("pos"));
        const auto* index = cell.find("state");
        if (!pos || !inside(*pos, *size) || !index || index->type() != TagType::int_ ||
            index->integer() < 0 || std::cmp_greater_equal(index->integer(), palette->items().size()))
            return std::unexpected("invalid block coordinate or palette index");
        const auto key = (pos->y * size->z + pos->z) * size->x + pos->x;
        if (occupied[key]) return std::unexpected("duplicate block position in template");
        occupied[key] = true;
        const auto* data = cell.find("nbt");
        const auto n = static_cast<std::size_t>(index->integer());
        if (trial) {
            try {
                auto state = materials[n];
                using Type = jigsaw::Material::Type;
                std::uint32_t object{};
                if (state.type == Type::connector) {
                    if (!data || plan.connectors_.size() >= 64) return std::unexpected("invalid trial connector count");
                    auto& join = plan.connectors_.emplace_back();
                    join.offset = *pos;
                    join.facing = state.front;
                    join.top = state.top;
                    const auto final = port(*data,join,true);
                    if (!final) return std::unexpected("invalid trial connector payload");
                    state = jigsaw::final_material(bundle,*final);
                } else if (state.type == Type::save_marker) {
                    // SAVE masks are editor markers. Their stored names or
                    // dimensions must never select another template.
                    const auto* id = data ? data->find("id") : nullptr;
                    const auto* mode = data ? data->find("mode") : nullptr;
                    if (!id || !mode || id->type() != TagType::string || id->text() != "minecraft:structure_block" ||
                        mode->type() != TagType::string || mode->text() != "SAVE" ||
                        !fields(*data,{"id","mode","author","ignoreEntities","integrity","metadata","mirror","name",
                            "posX","posY","posZ","powered","rotation","seed","showair","showboundingbox",
                            "sizeX","sizeY","sizeZ"}))
                        return std::unexpected("invalid trial save marker");
                    continue;
                } else if (!state.object.empty()) {
                    if (!data || plan.objects_.size() >= 4096) return std::unexpected("missing or excessive trial objects");
                    if (state.object == "campfire" || state.object == "furnace" || state.object == "blast_furnace")
                        plan.objects_.push_back(jigsaw::template_furniture(bundle,state,data,false));
                    else plan.objects_.push_back(jigsaw::trial_object(bundle,state,*data));
                    object = static_cast<std::uint32_t>(plan.objects_.size());
                } else if (data) return std::unexpected("unexpected trial object");
                if (state.type != Type::skip) {
                    // Sockets keep the order of their original payload even
                    // when they resolve to an ordinary full block.
                    if (data) bands[key] = 2;
                    else {
                        const auto wire = gameplay::physics::registry_state_of(
                            gameplay::BlockState::decode(state.states.front()).value()).value();
                        bands[key] = gameplay::registry::collision(wire) != gameplay::registry::Collision::full;
                    }
                    plan.blocks_.push_back({*pos,state.states,object});
                }
            } catch (const std::invalid_argument& e) {
                return std::unexpected(e.what());
            }
            continue;
        }
        auto entry = states[n];
        if (entry.socket) {
            if (!data || plan.connectors_.size() >= 64)
                return std::unexpected("missing or excessive jigsaw connector data");
            auto& join = plan.connectors_.emplace_back();
            join.offset = *pos;
            join.facing = entry.socket - 1;
            const auto replacement = connector(*data, *mapping, join);
            if (!replacement) return std::unexpected("unsupported jigsaw connector or final state");
            entry = *replacement;
        } else if (data) return std::unexpected("unsupported block data in template");
        if (!entry.skip)
            plan.blocks_.push_back({*pos, {entry.state, entry.quarter_turn, entry.state, entry.quarter_turn}});
    }
    if (trial) {
        // Canonicalize before rotation. A pack may supply an arbitrary NBT
        // list order, even when a capped processor depends on every index.
        const auto key = [&](const auto& cell) {
            const auto& p = cell.offset;
            return std::tuple{bands[(p.y * size->z + p.z) * size->x + p.x],p.y,p.x,p.z};
        };
        std::ranges::sort(plan.blocks_,{},key);
        std::ranges::sort(plan.connectors_,{},key);
    }
    if (plan.blocks_.empty() && plan.connectors_.empty()) return std::unexpected("empty template");
    return plan;
}

std::optional<BlockPos> PreparedTemplate::far_corner(const VersionBundle& bundle, DimensionId level,
                                                     BlockPos origin, TemplateRotation rotation,
                                                     TemplateMirror mirror) const noexcept {
    if (!bundle.rules || version_ != bundle.data_version || !valid_dimension(static_cast<std::uint8_t>(level)) ||
        !within_border(origin) || !bundle.shape(level).contains_y(origin.y) ||
        rotation < TemplateRotation::none || rotation > TemplateRotation::counterclockwise_90 ||
        mirror < TemplateMirror::none || mirror > TemplateMirror::front_back) return {};
    // A signed permutation has its extrema at opposite corners on each
    // axis. Coordinates are safe after bounding the origin and extent.
    const auto far = Transform{origin, rotation, mirror}.apply({size.x - 1, size.y - 1, size.z - 1});
    if (!within_border(far) || !bundle.shape(level).contains_y(far.y)) return {};
    return far;
}

std::expected<std::vector<SetBlock>, std::string> PreparedTemplate::place(
    const VersionBundle& bundle, DimensionId level, BlockPos origin, TemplateRotation rotation, TemplateMirror mirror) const {
    if (spatial_ || has_objects()) return std::unexpected("a spatial template needs the terrain writer");
    if (!far_corner(bundle, level, origin, rotation, mirror)) return std::unexpected("invalid template placement");
    const Transform transform{origin, rotation, mirror};
    const bool placement = has_player_rules(bundle.rules->id);
    std::vector<SetBlock> writes;
    writes.reserve(blocks_.size());
    for (const auto& block : blocks_) {
        const auto state = block.states[static_cast<unsigned>(rotation)];
        writes.push_back({transform.apply(block.offset), state, {}, placement});
    }
    return writes;
}

std::expected<std::vector<SetBlock>, std::string> place_template(
    const VersionBundle& bundle, std::string_view compressed, DimensionId level, BlockPos origin,
    TemplateRotation rotation, TemplateMirror mirror) {
    auto plan = prepare_template(bundle, compressed);
    if (!plan) return std::unexpected(plan.error());
    return plan->place(bundle, level, origin, rotation, mirror);
}
} // namespace circuit::server
