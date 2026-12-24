// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_terrain.hpp"
#include "world_codec.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/light.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <set>
#include <utility>

namespace circuit::server::jigsaw {
namespace {
using namespace contracts;
using namespace gameplay;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

// A missing property must not be filled from a default state. Otherwise
// an incomplete palette could authorize dropping unknown terrain.
std::optional<std::uint32_t> decode(const VersionBundle& bundle, const Tag& item) {
    const auto* name = item.find("Name");
    const auto* fields = item.find("Properties");
    if (!name || name->type() != TagType::string || !name->text().starts_with("minecraft:") ||
        item.keys().size() != (fields ? 2u : 1u)) return {};
    const auto block = registry::find_block(bundle.schema.content_release, name->text());
    if (!block) return {};
    std::vector<registry::Property> pairs;
    if (fields) {
        if (fields->type() != TagType::compound || fields->keys().empty() || fields->keys().size() > 32) return {};
        for (std::size_t i = 0; i < fields->keys().size(); ++i) {
            const auto& value = fields->items()[i];
            if (value.type() != TagType::string) return {};
            pairs.emplace_back(fields->keys()[i], value.text());
        }
    }
    const auto id = registry::state_of(*block, pairs);
    if (!id || registry::properties(*id).size() != pairs.size()) return {};
    return id;
}

struct Maps {
    std::array<std::uint32_t, 256> surface{}, floor{}, motion{}, bare{};

    bool matches(const Tag& saved, unsigned height) const {
        const auto equal = [&](const char* key, const auto& values) {
            const auto* tag = saved.find(key);
            return tag && tag->type() == TagType::long_array &&
                   tag->array() == pack_entries(values, static_cast<unsigned>(std::bit_width(height)));
        };
        return saved.keys().size() == 4 && equal("WORLD_SURFACE", surface) && equal("OCEAN_FLOOR", floor) &&
               equal("MOTION_BLOCKING", motion) && equal("MOTION_BLOCKING_NO_LEAVES", bare);
    }
};

bool section(const VersionBundle& bundle, const Tag& states, std::span<const BlockState, 4096> expected,
             std::uint32_t offset, Maps* maps) {
    const auto* palette = states.find("palette");
    const auto* words = states.find("data");
    if (!palette || palette->type() != TagType::list || palette->element() != TagType::compound ||
        palette->items().empty() || palette->items().size() > expected.size() ||
        states.keys().size() != (words ? 2u : 1u)) return false;
    const auto size = static_cast<unsigned>(palette->items().size());
    const auto bits = std::max(4u, static_cast<unsigned>(std::bit_width(size - 1)));
    const auto stride = 64u / bits;
    if (size == 1 ? words != nullptr : !words || words->type() != TagType::long_array ||
        words->array().size() != (expected.size() + stride - 1) / stride) return false;
    std::vector<std::uint32_t> ids;
    std::set<std::uint32_t> unseen;
    for (const auto& state : palette->items()) {
        const auto id = decode(bundle, state);
        if (!id || !unseen.insert(*id).second) return false;
        ids.push_back(*id);
    }
    // The words contain whole palette entries with zero padding at
    // their high ends. X varies first, then Z, then Y.
    std::uint64_t word{};
    for (unsigned i = 0; i < expected.size(); ++i) {
        if (words && i % stride == 0) {
            if (word) return false;
            word = static_cast<std::uint64_t>(words->array()[i / stride]);
        }
        const auto slot = static_cast<unsigned>(word & ((1u << bits) - 1));
        word >>= bits;
        const auto value = expected[i];
        const auto actual = physics::registry_state_of(value);
        if (slot >= size || !actual || ids[slot] != *actual) return false;
        if (!unseen.empty()) unseen.erase(*actual);
        if (!maps || value.is_air()) continue;
        const auto at = i & 255u;
        const auto height = offset + (i >> 8) + 1;
        const auto add = [=](auto& row) { row[at] = std::max(row[at], height); };
        add(maps->surface);
        if (registry::solid(*actual)) add(maps->floor);
        if (motion_blocking(value)) add(maps->motion);
        if (motion_blocking_no_leaves(value)) add(maps->bare);
    }
    return word == 0 && unseen.empty();
}
} // namespace

bool stored_terrain(const VersionBundle& bundle, ChunkPos pos, const Tag& root,
                    std::span<const BlockState> layers, const StructureBirth* placement,
                    DimensionId dimension, const Terrain* profile) {
    const auto& shape = bundle.shape(dimension);
    std::vector<BlockState> cells(static_cast<std::size_t>(shape.height) * 256, blocks::air());
    if (profile) {
        if (!layers.empty() || !profile->structure_survey()) return false;
        const auto field = profile->column(pos);
        const auto palette = profile->palette();
        if (field.size() != cells.size()) return false;
        for (std::size_t i = 0; i < cells.size(); ++i) {
            if (field[i] >= palette.size()) return false;
            cells[i] = palette[field[i]];
        }
    } else {
        if (layers.empty() || layers.size() > cells.size() / 256u) return false;
        for (std::size_t i = 0; i < layers.size(); ++i)
            std::fill_n(cells.data() + i * 256, 256, layers[i]);
    }
    if (placement) {
        for (const auto& [p, value] : placement->writes) {
            if (!shape.contains_y(p.y) || chunk_of(p) != pos) return false;
            const auto y = static_cast<std::size_t>(p.y - shape.min_y);
            cells[y * 256 + (section_local_index(p) & 255u)] = value;
        }
    }
    Maps maps;
    const auto* sections = root.find("sections");
    const auto* heights = root.find("Heightmaps");
    if (!sections || !heights || heights->type() != TagType::compound) return false;
    for (const auto& item : sections->items()) {
        const auto* y = item.find("Y");
        const auto* states = item.find("block_states");
        if (!y || y->type() != TagType::byte_ || !states) return false;
        const auto offset = static_cast<int>(y->integer()) * 16 - shape.min_y;
        if (offset < 0 || offset + 16 > shape.height ||
            !section(bundle, *states, std::span<const BlockState, 4096>{cells.data() + offset * 256, 4096},
                     static_cast<unsigned>(offset), placement ? &maps : nullptr)) return false;
    }
    return placement ? maps.matches(*heights, static_cast<unsigned>(shape.height)) : heights->keys().empty();
}
} // namespace circuit::server::jigsaw
