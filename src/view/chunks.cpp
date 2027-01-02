// SPDX-License-Identifier: AGPL-3.0-only
#include "chunks.hpp"
#include "recovery.hpp"
#include "spawner.hpp"
#include "pot_data.hpp"
#include "campfire_data.hpp"
#include "trial_data.hpp"
#include "../server/editor_data.hpp"
#include "../server/sign_data.hpp"
#include "../server/banner_io.hpp"
#include "../server/sensor_data.hpp"
#include "../server/registries.hpp"
#include <circuit/gameplay/light.hpp>
#include <algorithm>
#include <bit>
#include <iterator>
#include <numeric>
#include <span>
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
server::ColumnLight retain(server::ColumnLight light, bool skylight) {
    const auto& baseline = server::uncomputed_light(skylight);
    while (!light.empty() && light.back() == baseline) light.pop_back();
    light.shrink_to_fit();
    return light;
}

// An omitted light layer has no local emitter. Its sky is reconstructed
// from the lowest row of the next available layer above it. Check every
// row against the immediately adjacent layer so a run of omissions still
// preserves the sample, including shadows on otherwise empty columns.
bool can_omit(const runtime::SectionLight& current, const runtime::SectionLight& above, bool skylight) {
    if (std::ranges::any_of(current.block, [](auto byte) { return byte != 0; })) return false;
    if (!skylight) return true;
    constexpr auto row = 16 * 16 / 2;
    for (auto it = current.sky.begin(); it != current.sky.end(); it += row)
        if (!std::equal(above.sky.begin(), above.sky.begin() + row, it)) return false;
    return true;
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
                     std::string_view flat_biome, bool void_preset, gameplay::BiomeField::Handle biomes, bool stored_biomes,
                     bool current_projection)
    : bundle_(bundle), wire_(bundle.protocol, standard ? server::component_context(bundle, *standard)
                                                     : server::component_context(bundle)), palette_(make_palette(bundle)),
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
        current_v15_ = current_projection;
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
        for (const auto level : contracts::level_order) {
            const auto field = gameplay::BiomeField::select(biomes, level);
            if (!field) continue;
            if (level != contracts::DimensionId::overworld && !dimensions)
                throw std::invalid_argument("view: secondary terrain requires v15");
            for (const auto& name : field->palette()) {
                const auto id = server::registry_index(*standard, biome_registry, name);
                if (!id || !server::registry_index(*canonical, biome_registry, name))
                    throw std::invalid_argument("view: unresolved terrain biome");
                biome_ids_[std::to_underlying(level)].push_back(*id);
            }
        }
        biomes_ = std::move(biomes);
    }
}

std::optional<ColumnSnapshot> ChunkView::read(const runtime::Engine& engine, contracts::ChunkKey key, bool light_only) const {
    auto column = light_only ? engine.column_light(key) : engine.column(key);
    if (!column) return std::nullopt;
    const auto shape = bundle_.shape(key.dimension);
    const auto count = static_cast<std::size_t>(shape.sections());
    const auto light = column->light_tick;
    const bool upper = light && gameplay::has_upper_light(bundle_) && column->light.size() == count + 1;
    const bool blocks = column->key == key && column->min_y == shape.min_y && column->sections.size() == count;
    if (!blocks || column->tick != engine.time() || (!upper && column->light.size() != (light ? count : 0)) ||
        (column->light_sections && (!light || count > 30 ||
                                    (static_cast<std::uint64_t>(*column->light_sections) >> (count + 2)))) ||
        (light && *light != column->tick && (column->tick == 0 || *light != column->tick - 1)))
    {
        const std::logic_error error("view: inconsistent column snapshot");
        if (!wire_.tolerance() || !wire_.tolerance()(error, blocks ? "the light of a chunk" : "a chunk")) throw error;
        // The client keeps the light it has, or sees no such chunk at all.
        if (!blocks) return std::nullopt;
        column->light.clear();
        column->light_tick.reset();
        column->light_sections.reset();
    }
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

struct ChunkView::Biomes {
    gameplay::BiomeField::Cells generated;
    std::span<const std::uint8_t> cells;
    std::vector<std::int32_t> saved;
    std::span<const std::int32_t> palette;
    void write(Writer& out, std::size_t s, std::int32_t count, bool prefixed) const {
        std::array<std::int32_t, 64> ids;
        if (cells.empty()) ids.fill(palette.front());
        else for (std::size_t i = 0; i < ids.size(); ++i) ids[i] = palette[cells[s * 64 + i]];
        server::encode_biomes(out, ids, count, prefixed);
    }
};

// The result borrows the saved cells of the column.
void ChunkView::biomes(const ColumnSnapshot& column, Biomes& found) const {
    auto& [generated, cells, saved, palette] = found;
    if (column.biomes) {
        if (!column.biomes.accepts(column.key.dimension)) throw std::invalid_argument("view: wrong saved biome dimension");
        for (const auto& name : column.biomes.palette()) {
            const auto it = saved_keys_.find(name);
            if (it == saved_keys_.end()) throw std::invalid_argument("view: missing saved biome");
            saved.push_back(it->second);
        }
        palette = saved;
        cells = column.biomes.cells();
    } else if (const auto field = gameplay::BiomeField::select(biomes_, column.key.dimension)) {
        generated = field->column(column.key.pos);
        cells = generated;
        palette = biome_ids_[std::to_underlying(column.key.dimension)];
    }
    if (!palette.empty() && (palette.size() != 1 || !cells.empty()) && cells.size() != column.sections.size() * 64)
        throw std::invalid_argument("view: biome height mismatch");
}

// Without usable biomes the client sees the one its registry falls back to.
bool ChunkView::read_biomes(const ColumnSnapshot& column, Biomes& found) const {
    try {
        biomes(column, found);
        return true;
    } catch (const std::exception& e) {
        if (!wire_.tolerance() || !wire_.tolerance()(e, "the biomes of a chunk")) throw;
        found = {};
        return false;
    }
}

std::optional<protocol::Bytes> ChunkView::biome_update(const runtime::Engine& engine, contracts::ChunkKey key) const {
    const auto column = read(engine, key);
    if (!column || !column->biomes) return {};
    Biomes found;
    if (!read_biomes(*column, found)) return {};
    Writer data;
    for (std::size_t s = 0; s < column->sections.size(); ++s) found.write(data, s, biome_count_, bundle_.protocol < 770);
    Writer out;
    wire_.begin_biomes(out);
    out.varint(1).i32(key.pos.z).i32(key.pos.x).prefixed_bytes(data.bytes());
    return out.take();
}

protocol::Bytes ChunkView::encode(const ColumnSnapshot& column, const Encoding& encoding, bool omit_light) const {
    const auto shape = bundle_.shape(column.key.dimension);
    const bool modern = bundle_.protocol >= 770;
    Heightmaps maps;
    Writer data;
    Biomes found;
    (void)read_biomes(column, found);
    const auto& palette = found.palette;
    const auto write_biomes = [&](std::size_t s) { found.write(data, s, biome_count_, !modern); };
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
            // An unavailable state displays as ordinary air. Cave and
            // void air keep their own IDs but also leave the maps alone.
            if (!states[i] || block.is_air()) continue;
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
    // A new watcher receives the current block entity in the column,
    // without an extra incremental update or a replay of earlier effects.
    if (bundle_.rules && contracts::has_player_rules(bundle_.rules->id) && !column.block_entities.empty()) {
        // One large banner or sign, or many of them, must not make the column
        // too large to send: a client would then never receive it. What does
        // not fit is sent without its data.
        Writer entries;
        std::int32_t count = 0;
        const auto add = [&](contracts::BlockPos pos, std::int32_t type, const protocol::nbt::Tag& tag) {
            Writer data;
            server::write_client_data(data, tag);
            entries.u8(static_cast<std::uint8_t>(((pos.x & 15) << 4) | (pos.z & 15)))
                .i16(static_cast<std::int16_t>(pos.y)).varint(type);
            if (entries.bytes().size() + data.bytes().size() <= server::max_column_client_data) entries.raw(data.bytes());
            else protocol::nbt::write_network(entries, protocol::nbt::Tag::compound());
            ++count;
        };
        const auto empty = [] { return protocol::nbt::Tag::compound(); };
        const auto data = [&](std::string_view part, auto make) { return recovery::tile_data(wire_.tolerance(), part, make); };
        for (const auto& [pos, block] : column.block_entities) {
            if (current_v15_) {
                if (!block.saved.empty()) {
                    if (const auto flag = data("a banner", [&] { return server::banners::data(block.saved, wire_.protocol()); })) {
                        add(pos, 20, *flag);
                        continue;
                    }
                }
                if (block.editor) {
                    add(pos, server::editor_type(block.editor), data("a structure or jigsaw block", [&] {
                        return server::editor_data(block.editor, wire_.protocol()); }));
                    continue;
                }
                if (block.treasure) {
                    add(pos, 40, data("a suspicious block", [&] { return excavation_data(block.treasure, wire_); }).value_or(empty()));
                    continue;
                }
                if (block.trial) {
                    add(pos, block.trial.spawner() ? 43 : 44, data("a trial block", [&] {
                        const auto index = static_cast<std::size_t>((pos.y - column.min_y) / 16);
                        const auto& section = column.sections.at(index);
                        if (!section) throw std::logic_error("missing trial section");
                        return trial_data(block.trial, section->at(contracts::section_local_index(pos)), wire_);
                    }));
                    continue;
                }
                if (block.conduit) {
                    add(pos, 26, data("a conduit", [&] { return server::conduit_data(*block.conduit, wire_.protocol()); }));
                    continue;
                }
                if (block.gateway) {
                    add(pos, 22, data("a gateway", [&] { return server::gateway_data(*block.gateway, wire_.protocol()); }));
                    continue;
                }
                if (block.sign) {
                    add(pos, block.sign->hanging ? 8 : 7, data("a sign", [&] { return server::sign_data(*block.sign, wire_.protocol()); }));
                    continue;
                }
                if (block.campfire) {
                    add(pos, 33, data("a campfire", [&] { return campfire_data(block.slots, wire_); }).value_or(empty()));
                    continue;
                }
                if (block.pot_sherds) {
                    add(pos, 41, data("a decorated pot", [&] { return pot_data(block, wire_); }).value_or(empty()));
                    continue;
                }
                if (block.spawner) {
                    add(pos, 9, data("a spawner", [&] { return spawner_data(*block.spawner, block.plan); }));
                    continue;
                }
            }
            if (block.kind != gameplay::BlockType::beacon) continue;
            auto tag = empty();
            tag.set("Levels", protocol::nbt::Tag::int_(block.levels));
            add(pos, 15, tag);
        }
        out.varint(count).raw(entries.bytes());
    } else out.varint(0);
    if (omit_light) {
        // Four zero-length masks and two zero-length array lists.
        for (int i = 0; i < 6; ++i) out.varint(0);
        return out.take();
    }
    const bool skylight = gameplay::has_skylight(bundle_, column.key.dimension);
    std::vector<std::int32_t> sections;
    const bool compact = current_v15_ && column.light_tick && column.light_sections;
    if (compact) {
        const auto& fallback = server::uncomputed_light(skylight);
        const auto sample = [&](std::size_t index) -> const auto& {
            return index < column.light.size() ? column.light[index] : fallback;
        };
        const auto mask = *column.light_sections;
        sections.reserve(std::popcount(mask));
        if (mask & 1) sections.push_back(-1);
        for (std::size_t i = 0; i <= column.sections.size(); ++i) {
            if ((mask & (std::uint32_t{2} << i)) || !can_omit(sample(i), sample(i + 1), skylight))
                sections.push_back(static_cast<std::int32_t>(i));
        }
    } else {
        sections.resize(column.sections.size() + 2);
        std::iota(sections.begin(), sections.end(), -1);
    }
    server::write_light(out, column.light_tick ? &column.light : nullptr, shape, sections, skylight, compact);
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
    // A client that joined with the one-biome table keeps showing plains
    // after a command changes a biome.
    if (layout != net::RegistryLayout::standard) column->biomes = {};
    const auto* encoding = &encodings_.at(std::to_underlying(layout));
    if (layout == net::RegistryLayout::standard) {
        if (overworld_ && key.dimension == contracts::DimensionId::overworld) encoding = &*overworld_;
        if (nether_ && key.dimension == contracts::DimensionId::the_nether) encoding = &*nether_;
        if (end_ && key.dimension == contracts::DimensionId::the_end) encoding = &*end_;
    }
    const bool sampled = current_v15_ && column->light_sections.has_value();
    auto bytes = encode(*column, *encoding, !sampled && implicit_light(engine, *column));
    // Another watcher joining this generation must not advance the
    // baseline of existing watchers, even if light is still pending.
    auto [it, fresh] = sent_.try_emplace(key);
    if (fresh || it->second.generation != column->generation)
        it->second = {column->generation, column->tick,
                      retain(std::move(column->light), gameplay::has_skylight(bundle_, key.dimension))};
    if (!column->light_tick) {
        it->second.fallback_sent = true;
        unlit_.insert(key);
    }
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
    std::erase_if(unlit_, [&](auto key) { return !sent_.contains(key); });
    if (sent_.empty()) return updates;
    std::vector<contracts::ChunkKey> joined;
    std::span<const contracts::ChunkKey> keys = engine.light_candidates();
    if (!unlit_.empty()) {
        std::ranges::set_union(keys, unlit_, std::back_inserter(joined));
        keys = joined;
    }
    for (const auto key : keys) {
        const auto it = sent_.find(key);
        if (it == sent_.end() || it->second.tick == engine.time()) continue;
        auto& sent = it->second;
        auto column = read(engine, key, true);
        if (!column || column->generation != sent.generation) {
            sent_.erase(it);
            continue;
        }
        if (!column->light_tick) {
            unlit_.insert(key);
            continue;
        }
        unlit_.erase(key);
        const auto skylight = gameplay::has_skylight(bundle_, key.dimension);
        const auto& baseline = server::uncomputed_light(skylight);
        std::vector<std::int32_t> changed;
        // The optional upper section can disappear after the last emitter
        // goes out. Send a clear even though the new sample ends below it.
        const auto count = std::max(column->light.size(), sent.sections.size());
        for (std::size_t i = 0; i < count; ++i) {
            const auto& previous = i < sent.sections.size() ? sent.sections[i] : baseline;
            const auto& current = i < column->light.size() ? column->light[i] : baseline;
            // Repair both the old watchers' sample and the fallback
            // sent to any new watchers while light was unavailable.
            if (current != previous || (sent.fallback_sent && current != baseline))
                changed.push_back(static_cast<std::int32_t>(i));
        }
        if (!changed.empty()) {
            Writer out;
            wire_.begin_light(out, key.pos.x, key.pos.z);
            server::write_light(out, &column->light, bundle_.shape(key.dimension), changed, skylight);
            updates.push_back({key, sent.generation, out.take(), {}, {}, sent.fallback_sent});
            sent.sections = retain(std::move(column->light), skylight);
        }
        sent.fallback_sent = false;
        sent.tick = column->tick;
    }
    return updates;
}

} // namespace circuit::view
