// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_template.hpp"
#include <circuit/evidence/content.hpp>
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
// Only explicit external templates are read. A missing cell preserves
// existing terrain, while a cell whose palette entry is air clears it.
namespace circuit::server {
namespace {
using namespace contracts;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
namespace registry = gameplay::registry;
constexpr std::size_t compressed_limit = 2 << 20, expanded_limit = 4 << 20;
constexpr std::size_t write_limit = 32768;
constexpr int side_limit = 48;

std::expected<Tag, std::string> read_root(std::string_view bytes) {
    if (bytes.empty() || bytes.size() > compressed_limit) return std::unexpected("invalid template size");
    std::vector<std::byte> data(expanded_limit + 1);
    z_stream z{};
    z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(bytes.data()));
    z.avail_in = static_cast<uInt>(bytes.size());
    z.next_out = reinterpret_cast<Bytef*>(data.data());
    z.avail_out = static_cast<uInt>(data.size());
    if (inflateInit2(&z, MAX_WBITS + 16) != Z_OK) return std::unexpected("cannot start template decoder");
    const auto status = inflate(&z, Z_FINISH);
    const auto size = z.total_out;
    const bool exact = z.avail_in == 0;
    inflateEnd(&z);
    if (status != Z_STREAM_END || !exact || size > expanded_limit)
        return std::unexpected("invalid or oversized gzip template");
    protocol::Reader reader(std::span<const std::byte>(data).first(size));
    std::string name;
    auto root = protocol::nbt::read_named(reader, name, {.max_depth = 16, .max_bytes = expanded_limit,
                                                        .reject_duplicate_keys = true});
    if (!root || reader.remaining() || root->type() != TagType::compound)
        return std::unexpected("invalid structure NBT");
    return std::move(*root);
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
    bool swaps_axes() const noexcept {
        return turn == TemplateRotation::clockwise_90 || turn == TemplateRotation::counterclockwise_90;
    }
};

struct Cell {
    std::uint32_t state{}, quarter_turn{};
    bool skip{};
};

// Accept solid, inert building materials and the axial log family. Do
// not discard block-entity payloads or guess at directional properties.
std::optional<Cell> decode_cell(const Tag& tag, const evidence::ContentMapping& mapping) {
    if (!fields(tag, {"Name", "Properties"})) return {};
    const auto* id = tag.find("Name");
    if (!id || id->type() != TagType::string || !id->text().starts_with("minecraft:")) return {};
    const auto name = std::string_view(id->text()).substr(10);
    const auto* properties = tag.find("Properties");
    const bool axial = name.ends_with("_log") || name.ends_with("_wood") || name.ends_with("_stem") ||
                       name.ends_with("_hyphae") || name == "quartz_pillar" || name == "hay_block";
    constexpr std::string_view inert[]{
        "air", "structure_void", "stone", "smooth_stone", "cobblestone", "dirt", "obsidian",
        "bricks", "stone_bricks", "mossy_stone_bricks", "polished_andesite", "andesite",
        "granite", "diorite", "deepslate_bricks", "terracotta", "glass", "clay", "netherrack",
        "end_stone", "sandstone", "quartz_block", "gold_block", "iron_block", "diamond_block",
        "emerald_block", "lapis_block", "coal_block", "bedrock"};
    if (!axial && std::ranges::find(inert, name) == std::end(inert) && !name.ends_with("_planks") &&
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
} // namespace

std::expected<PreparedTemplate, std::string> prepare_template(const VersionBundle& bundle, std::string_view compressed) {
    const auto* mapping = evidence::ContentMapping::for_game_version(bundle.schema.content_release);
    if (!mapping || !bundle.rules || bundle.data_version <= 0)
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
    for (const auto& value : palette->items()) {
        auto state = decode_cell(value, *mapping);
        if (!state) return std::unexpected("unsupported template palette entry");
        states.push_back(*state);
    }
    PreparedTemplate plan(*size, bundle.data_version);
    std::vector<bool> occupied(size->x * size->y * size->z);
    plan.blocks_.reserve(cells->items().size());
    for (const auto& cell : cells->items()) {
        if (!fields(cell, {"pos", "state"})) return std::unexpected("unsupported block data in template");
        const auto pos = coordinates(cell.find("pos"));
        const auto* index = cell.find("state");
        if (!pos || !inside(*pos, *size) || !index || index->type() != TagType::int_ ||
            index->integer() < 0 || std::cmp_greater_equal(index->integer(), states.size()))
            return std::unexpected("invalid block coordinate or palette index");
        const auto key = (pos->y * size->z + pos->z) * size->x + pos->x;
        if (occupied[key]) return std::unexpected("duplicate block position in template");
        occupied[key] = true;
        const auto& entry = states[static_cast<std::size_t>(index->integer())];
        if (!entry.skip) plan.blocks_.push_back({*pos, entry.state, entry.quarter_turn});
    }
    if (plan.blocks_.empty()) return std::unexpected("empty template");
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
    if (!far_corner(bundle, level, origin, rotation, mirror)) return std::unexpected("invalid template placement");
    const Transform transform{origin, rotation, mirror};
    const bool placement = has_player_rules(bundle.rules->id);
    std::vector<SetBlock> writes;
    writes.reserve(blocks_.size());
    for (const auto& block : blocks_) {
        const auto state = transform.swaps_axes() ? block.quarter_turn : block.state;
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
