// SPDX-License-Identifier: AGPL-3.0-only
#include "chunks.hpp"
#include <circuit/gameplay/light.hpp>
#include <algorithm>
#include <bit>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace circuit::view {
namespace {
using protocol::Writer;
using runtime::ColumnSnapshot;

server::BlockPalette make_palette(const contracts::VersionBundle& bundle) {
    const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
    const auto* mapping = evidence::ContentMapping::for_game_version(bundle.schema.content_release);
    if (!tables || !mapping) throw std::invalid_argument("view: missing chunk palette");
    return {*tables, *mapping};
}

constexpr std::string_view biome_registry = "minecraft:worldgen/biome";

// A caller can supply a different entry order. Validate its keys before
// looking up IDs, since a first match would hide ambiguous registrations.
void validate_biomes(const std::vector<server::RegistryEntries>& registries) {
    bool seen = false;
    for (const auto& r : registries) {
        if (r.registry != biome_registry) continue;
        if (seen || !std::in_range<std::int32_t>(r.entries.size()))
            throw std::invalid_argument("view: invalid biome registry");
        seen = true;
        auto keys = r.entries;
        for (auto name : keys)
            if (!name.contains(':') || name.starts_with(':') || !protocol::valid_identifier(name))
                throw std::invalid_argument("view: invalid biome key");
        std::ranges::sort(keys);
        if (std::ranges::adjacent_find(keys) != keys.end()) throw std::invalid_argument("view: duplicate biome key");
    }
}

std::int32_t minimal_plains(const contracts::VersionBundle& bundle) {
    const auto* registries = server::registries_with_data(bundle.schema.registries);
    if (registries)
        for (const auto& r : *registries) {
            if (r.registry != biome_registry) continue;
            for (std::size_t i = 0; i < r.entries.size(); ++i)
                if (r.entries[i].first == default_flat_biome) return static_cast<std::int32_t>(i);
        }
    throw std::invalid_argument("view: missing plains in minimal registries");
}

// Keep the exact nibbles only through the last non-default section.
// In particular, a flat world needs one section per observed column.
server::ColumnLight retain(server::ColumnLight light) {
    while (!light.empty() && light.back() == server::uncomputed_light()) light.pop_back();
    light.shrink_to_fit();
    return light;
}

struct Heightmaps {
    std::array<std::uint32_t, 256> surface{}, motion{}, no_leaves{};

    void write(Writer& out, unsigned height, bool modern) const {
        const auto bits = std::bit_width(height);
        if (modern) {
            // The list of (type, packed heights) includes MOTION_BLOCKING_NO_LEAVES.
            out.varint(3);
            for (const auto& [type, map] : {std::pair{1, &surface}, {4, &motion}, {5, &no_leaves}}) {
                const auto packed = server::pack_entries(*map, bits);
                out.varint(type).varint(static_cast<std::int32_t>(packed.size()));
                for (auto word : packed) out.i64(word);
            }
        } else {
            using protocol::nbt::Tag;
            auto maps = Tag::compound();
            maps.set("MOTION_BLOCKING", Tag::long_array(server::pack_entries(motion, bits)));
            maps.set("WORLD_SURFACE", Tag::long_array(server::pack_entries(surface, bits)));
            protocol::nbt::write_network(out, maps);
        }
    }
};
} // namespace

ChunkView::ChunkView(const contracts::VersionBundle& bundle, const std::vector<server::RegistryEntries>* standard,
                     std::string_view flat_biome, bool void_preset, gameplay::BiomeField::Handle biomes, bool stored_biomes)
    : bundle_(bundle), wire_(bundle.protocol), palette_(make_palette(bundle)),
      direct_bits_(std::bit_width(static_cast<unsigned>(protocol::ContentTables::for_protocol(bundle.protocol)->state_count() - 1))) {
    const auto* canonical = server::synced_registries(bundle.schema.registries);
    if (!canonical || !server::registry_index(*canonical, biome_registry, flat_biome))
        throw std::invalid_argument("view: unknown flat biome");
    if (void_preset) {
        if (flat_biome != "minecraft:the_void") throw std::invalid_argument("view: invalid void preset biome");
        void_lighting_.emplace();
    }
    if (standard) validate_biomes(*standard);
    else standard = canonical;
    const auto plains = server::registry_index(*standard, biome_registry, default_flat_biome);
    const auto flat = server::registry_index(*standard, biome_registry, flat_biome);
    if (!plains || !flat) throw std::invalid_argument("view: missing biome in standard registries");
    const auto prepare = [&](std::int32_t id) {
        Writer empty;
        server::encode_section(empty, {}, id, direct_bits_, bundle.protocol < 770, 0);
        return Encoding{id, empty.take()};
    };
    encodings_.at(std::to_underlying(net::RegistryLayout::standard)) = prepare(*plains);
    encodings_.at(std::to_underlying(net::RegistryLayout::minimal)) = prepare(minimal_plains(bundle));
    if (flat != plains) overworld_ = prepare(*flat);
    const auto registry = std::ranges::find(*standard, biome_registry, &server::RegistryEntries::registry);
    biome_count_ = static_cast<std::int32_t>(registry->entries.size());
    const bool dimensions = bundle.rules && bundle.rules->id == contracts::portal_rules;
    if (stored_biomes && !dimensions) throw std::invalid_argument("view: stored biomes require v15");
    if (dimensions) {
        stored_biomes_ = stored_biomes;
        for (std::int32_t i = 0; i < biome_count_; ++i) {
            const auto name = registry->entries[static_cast<std::size_t>(i)];
            if (server::registry_index(*canonical, biome_registry, name)) saved_keys_.emplace(name, i);
        }
        auto fallback = [&](const char* name) {
            const auto it = saved_keys_.find(name);
            if (it == saved_keys_.end()) throw std::invalid_argument("view: missing dimension biome");
            return prepare(it->second);
        };
        nether_ = fallback("minecraft:nether_wastes");
        end_ = fallback("minecraft:the_end");
    }
    if (biomes) {
        if (biomes->release() != bundle.id || void_preset || overworld_)
            throw std::invalid_argument("view: inconsistent biome source");
        for (const auto& name : biomes->palette()) {
            const auto id = server::registry_index(*standard, biome_registry, name);
            if (!id || !server::registry_index(*canonical, biome_registry, name))
                throw std::invalid_argument("view: unresolved terrain biome");
            biome_ids_.push_back(*id);
        }
        biomes_ = std::move(biomes);
    }
}

std::optional<ColumnSnapshot> ChunkView::read(const runtime::Engine& engine, contracts::ChunkKey key) const {
    auto column = engine.column(key);
    if (!column) return std::nullopt;
    const auto shape = bundle_.shape(key.dimension);
    const auto count = static_cast<std::size_t>(shape.sections());
    const auto light = column->light_tick;
    if (column->key != key || column->tick != engine.time() || column->min_y != shape.min_y ||
        column->sections.size() != count || column->light.size() != (light ? count : 0) ||
        (light && *light != column->tick && (column->tick == 0 || *light != column->tick - 1)))
        throw std::logic_error("view: inconsistent column snapshot");
    return column;
}

bool ChunkView::implicit_light(const runtime::Engine& engine, const ColumnSnapshot& column) {
    if (!void_lighting_ || column.key.dimension != contracts::DimensionId::overworld) return false;
    auto& cache = *void_lighting_;
    if (cache.tick != column.tick) {
        cache.empty.clear();
        cache.tick = column.tick;
    }
    const auto empty = [](const ColumnSnapshot& snapshot) {
        return std::ranges::all_of(snapshot.sections, [](const auto& section) {
            return !section || std::ranges::all_of(*section, [](auto block) { return block == gameplay::blocks::air(); });
        });
    };
    const bool clear = empty(column);
    cache.empty.insert_or_assign(column.key, clear);
    // The light sample can still refer to a block removed this tick.
    if (!clear || std::ranges::any_of(column.light, [](const auto& l) { return l != server::uncomputed_light(); }))
        return false;

    // Both releases retain light around occupied sections, including in
    // diagonal neighbours. An unavailable neighbour proves nothing.
    const auto [dimension, center] = column.key;
    constexpr auto edge = contracts::world_border / 16;
    if (center.x <= -edge || center.x >= edge - 1 || center.z <= -edge || center.z >= edge - 1) return false;
    for (int x = -1; x <= 1; ++x)
        for (int z = -1; z <= 1; ++z) {
            if (!x && !z) continue;
            const contracts::ChunkKey key{dimension, {center.x + x, center.z + z}};
            auto [it, inserted] = cache.empty.try_emplace(key, false);
            if (inserted) {
                const auto other = read(engine, key);
                it->second = other && empty(*other);
            }
            if (!it->second) return false;
        }
    return true;
}

protocol::Bytes ChunkView::encode(const ColumnSnapshot& column, const Encoding& encoding, bool omit_light) const {
    const auto shape = bundle_.shape(column.key.dimension);
    const bool modern = bundle_.protocol >= 770;
    Heightmaps maps;
    Writer data;
    gameplay::BiomeField::Cells generated;
    std::span<const std::uint8_t> cells;
    std::vector<std::int32_t> saved;
    std::span<const std::int32_t> palette;
    if (column.biomes) {
        if (!column.biomes.accepts(column.key.dimension)) throw std::invalid_argument("view: wrong saved biome dimension");
        for (const auto& name : column.biomes.palette()) {
            const auto it = saved_keys_.find(name);
            if (it == saved_keys_.end()) throw std::invalid_argument("view: missing saved biome");
            saved.push_back(it->second);
        }
        palette = saved;
        cells = column.biomes.cells();
    } else if (biomes_ && column.key.dimension == contracts::DimensionId::overworld) {
        generated = biomes_->column(column.key.pos);
        cells = generated;
        palette = biome_ids_;
    }
    if (!palette.empty() && (palette.size() != 1 || !cells.empty()) && cells.size() != column.sections.size() * 64)
        throw std::invalid_argument("view: biome height mismatch");
    const auto write_biomes = [&](std::size_t s) {
        std::array<std::int32_t, 64> ids;
        if (cells.empty()) ids.fill(palette.front());
        else for (std::size_t i = 0; i < ids.size(); ++i) ids[i] = palette[cells[s * 64 + i]];
        server::encode_biomes(data, ids, biome_count_, !modern);
    };
    for (std::size_t s = 0; s < column.sections.size(); ++s) {
        const auto& blocks = column.sections[s];
        if (!blocks) {
            if (palette.empty()) data.raw(encoding.empty_section);
            else {
                server::encode_block_states(data, nullptr, direct_bits_, !modern, 0);
                write_biomes(s);
            }
            continue;
        }
        std::array<std::int32_t, 4096> states{};
        std::int32_t non_air = 0;
        // Scan bottom to top. X is fastest, followed by Z and then Y.
        for (std::size_t i = 0; i < blocks->size(); ++i) {
            const auto block = (*blocks)[i];
            if (block == gameplay::blocks::air()) continue;
            states[i] = palette_.wire(block);
            if (block.is_air()) continue; // cave and void air still have distinct wire IDs
            ++non_air;
            const auto cell = i & 255;
            const auto height = static_cast<std::uint32_t>(s * 16 + (i >> 8) + 1);
            maps.surface[cell] = height;
            if (gameplay::motion_blocking(block)) maps.motion[cell] = height;
            if (modern && gameplay::motion_blocking_no_leaves(block)) maps.no_leaves[cell] = height;
        }
        if (palette.empty()) server::encode_section(data, states, encoding.biome, direct_bits_, !modern, non_air);
        else {
            server::encode_block_states(data, &states, direct_bits_, !modern, non_air);
            write_biomes(s);
        }
    }

    Writer out;
    wire_.begin_chunk(out);
    out.i32(column.key.pos.x).i32(column.key.pos.z);
    maps.write(out, static_cast<unsigned>(shape.height), modern);
    out.prefixed_bytes(data.bytes());
    // Persistent player sessions include existing beacons with the
    // column. Only a newly placed beacon needs a later block entity packet.
    if (bundle_.rules && contracts::has_player_rules(bundle_.rules->id) && !column.block_entities.empty()) {
        const auto count = std::ranges::count_if(column.block_entities, [](const auto& entry) {
            return entry.second.kind == gameplay::BlockType::beacon;
        });
        out.varint(static_cast<std::int32_t>(count));
        for (const auto& [pos, block] : column.block_entities) {
            if (block.kind != gameplay::BlockType::beacon) continue;
            const auto local = static_cast<std::uint8_t>(((pos.x & 15) << 4) | (pos.z & 15));
            out.u8(local).i16(static_cast<std::int16_t>(pos.y)).varint(15);
            auto tag = protocol::nbt::Tag::compound();
            tag.set("Levels", protocol::nbt::Tag::int_(block.levels));
            protocol::nbt::write_network(out, tag);
        }
    } else out.varint(0);
    if (omit_light) {
        // Four zero-length masks and two zero-length array lists.
        for (int i = 0; i < 6; ++i) out.varint(0);
        return out.take();
    }
    std::vector<std::int32_t> all(column.sections.size() + 2);
    std::iota(all.begin(), all.end(), -1);
    server::write_light(out, column.light_tick ? &column.light : nullptr, shape, all);
    return out.take();
}

std::optional<ChunkPacket> ChunkView::chunk(const runtime::Engine& engine, contracts::ChunkKey key,
                                             net::RegistryLayout layout) {
    if (!supports(layout)) throw std::invalid_argument("view: incompatible biome layout");
    auto column = read(engine, key);
    if (!column) {
        forget(key);
        return std::nullopt;
    }
    if (column->biomes && layout != net::RegistryLayout::standard)
        throw std::invalid_argument("view: saved biomes require standard registries");
    const auto* encoding = &encodings_.at(std::to_underlying(layout));
    if (layout == net::RegistryLayout::standard) {
        if (overworld_ && key.dimension == contracts::DimensionId::overworld) encoding = &*overworld_;
        if (nether_ && key.dimension == contracts::DimensionId::the_nether) encoding = &*nether_;
        if (end_ && key.dimension == contracts::DimensionId::the_end) encoding = &*end_;
    }
    auto bytes = encode(*column, *encoding, implicit_light(engine, *column));
    // Another watcher joining this generation must not advance the
    // baseline of existing watchers, even if light is still pending.
    auto [it, fresh] = sent_.try_emplace(key);
    if (fresh || it->second.generation != column->generation)
        it->second = {column->generation, column->tick, retain(std::move(column->light))};
    ChunkPacket packet{key, column->generation, std::move(bytes)};
    packet.entities.reserve(column->entities.size());
    for (const auto& entity : column->entities) packet.entities.push_back(entity.id);
    if (!bundle_.rules || !contracts::has_player_rules(bundle_.rules->id))
        for (const auto& [pos, block] : column->block_entities)
            if (block.kind == gameplay::BlockType::beacon) packet.beacons.emplace_back(pos, block.levels);
    return packet;
}

std::vector<ChunkPacket> ChunkView::light_updates(const runtime::Engine& engine) {
    std::vector<ChunkPacket> updates;
    if (sent_.empty()) return updates;
    for (const auto key : engine.light_candidates()) {
        const auto it = sent_.find(key);
        if (it == sent_.end() || it->second.tick == engine.time()) continue;
        auto& sent = it->second;
        auto column = read(engine, key);
        if (!column || column->generation != sent.generation) {
            sent_.erase(it);
            continue;
        }
        if (!column->light_tick) continue;
        std::vector<std::int32_t> changed;
        for (std::size_t i = 0; i < column->light.size(); ++i) {
            const auto& previous = i < sent.sections.size() ? sent.sections[i] : server::uncomputed_light();
            if (column->light[i] != previous) changed.push_back(static_cast<std::int32_t>(i));
        }
        if (!changed.empty()) {
            Writer out;
            wire_.begin_light(out, key.pos.x, key.pos.z);
            server::write_light(out, &column->light, bundle_.shape(key.dimension), changed);
            updates.push_back({key, sent.generation, out.take()});
            sent.sections = retain(std::move(column->light));
        }
        sent.tick = column->tick;
    }
    return updates;
}

} // namespace circuit::view
