// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_stages.hpp"
#include "structure_terrain.hpp"
#include "world_codec.hpp"
#include <circuit/gameplay/terrain.hpp>
#include <bit>
#include <bitset>
#include <algorithm>
#include <utility>

namespace circuit::server::jigsaw {
using namespace contracts;
using namespace gameplay;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
namespace {

const Tag* field(const Tag& t, std::string_view name, TagType kind) {
    const auto* value = t.find(name);
    return value && value->type() == kind ? value : nullptr;
}

bool zero_queues(const Tag& root, int sections) {
    for (const auto* key : {"block_ticks", "fluid_ticks", "block_entities", "entities"}) {
        const auto* list = field(root, key, TagType::list);
        if (!list || !list->items().empty()) return false;
    }
    const auto* work = field(root, "PostProcessing", TagType::list);
    if (!work || !std::cmp_equal(work->items().size(), sections)) return false;
    for (const auto& list : work->items())
        if (list.type() != TagType::list || !list.items().empty()) return false;
    return true;
}

Tag air_column(int number) {
    auto section = Tag::compound();
    section.set("Y", Tag::byte(static_cast<std::int8_t>(number)));
    section.set("biomes", Tag::compound()).set("palette", Tag::list(TagType::string))
           .push(Tag::string("minecraft:plains"));
    auto cell = Tag::compound();
    cell.set("Name", Tag::string("minecraft:air"));
    section.set("block_states", Tag::compound()).set("palette", Tag::list(TagType::compound)).push(std::move(cell));
    return section;
}

bool matches_biomes(const Tag& saved, const BiomeField* source, const BiomeField::Cells& cells,
                    std::string_view fixed, std::size_t section) {
    const auto* entries = field(saved, "palette", TagType::list);
    if (!entries || entries->element() != TagType::string ||
        entries->items().empty() || entries->items().size() > 64) return false;
    if (!source) return saved.keys().size() == 1 && entries->items().size() == 1 &&
                         entries->items().front().text() == fixed;
    const auto names = source->palette();
    if (cells.size() < (section + 1) * 64u) return false;
    std::map<std::string_view, std::uint32_t> indices;
    for (const auto& entry : entries->items())
        if (!indices.emplace(entry.text(), static_cast<std::uint32_t>(indices.size())).second) return false;
    std::array<std::uint32_t, 64> values{};
    std::bitset<64> used;
    for (std::size_t n = 0; n < values.size(); ++n) {
        const auto slot = cells[section * 64 + n];
        if (slot >= names.size()) return false;
        const auto match = indices.find(names[slot]);
        if (match == indices.end()) return false;
        values[n] = match->second;
        used.set(match->second);
    }
    if (used.count() != indices.size()) return false;
    if (indices.size() == 1) return saved.keys().size() == 1;
    const auto* words = field(saved, "data", TagType::long_array);
    const auto width = std::bit_width(static_cast<unsigned>(indices.size() - 1));
    return words && saved.keys().size() == 2 && words->array() == pack_entries(values, width);
}

bool stage_header(const Tag& root, const WorldShape& shape, std::string_view biome,
                  bool terrain, const Terrain* profile, ChunkPos pos, bool proposal = false) {
    // Required fields are checked individually here and by
    // PendingStructureColumn::read. Extra fields must not disappear.
    constexpr std::string_view names[]{"DataVersion", "Status", "xPos", "yPos", "zPos", "LastUpdate",
        "InhabitedTime", "Heightmaps", "PostProcessing", "block_ticks", "fluid_ticks", "block_entities",
        "entities", "structures", "sections"};
    // An empty carving mask is emitted by the noise generator even
    // for a biome without carvers. A nonempty mask is unfinished work.
    const auto* mask = root.find("carving_mask");
    if (mask && (!profile || !terrain || mask->type() != TagType::long_array || !mask->array().empty())) return false;
    if (!proposal && root.keys().size() != std::size(names) + (mask ? 1u : 0u)) return false;
    for (const auto& key : root.keys()) {
        if (key == "carving_mask" || std::ranges::contains(names, key)) continue;
        // A foreign flag on a start prevents exact continuation. It does
        // not turn an otherwise empty proposal into a populated column.
        if (!proposal || root.find(key)->type() != TagType::byte_) return false;
    }
    const auto base = shape.min_y >> 4;
    const auto* y = field(root, "yPos", TagType::int_);
    const auto* update = field(root, "LastUpdate", TagType::long_);
    const auto* time = field(root, "InhabitedTime", TagType::long_);
    const auto* heights = field(root, "Heightmaps", TagType::compound);
    const auto* sections = field(root, "sections", TagType::list);
    const auto count = shape.sections();
    if (!y || y->integer() != base || !update || update->integer() < 0 || !time || time->integer() ||
        !heights || (!terrain && !heights->keys().empty()) || !zero_queues(root, count) || !sections ||
        !std::cmp_equal(sections->items().size(), count)) return false;
    const auto* source = profile ? profile->biomes().get() : nullptr;
    const auto cells = source ? source->column(pos) : BiomeField::Cells{};
    std::vector<bool> seen(count);
    for (const auto& cell : sections->items()) {
        if (cell.type() != TagType::compound || cell.keys().size() != 3) return false;
        const auto* number = field(cell, "Y", TagType::byte_);
        if (!number) return false;
        const int n = static_cast<int>(number->integer()) - base;
        if (n < 0 || n >= count || seen[n]) return false;
        seen[n] = true;
        const auto* biomes = field(cell, "biomes", TagType::compound);
        const auto* blocks = field(cell, "block_states", TagType::compound);
        if (!biomes || !blocks || !matches_biomes(*biomes, source, cells, biome, n)) return false;
        if (terrain) continue;
        const auto* states = field(*blocks, "palette", TagType::list);
        if (blocks->keys().size() != 1 || !states || states->element() != TagType::compound ||
            states->items().size() != 1 || states->items().front().keys().size() != 1) return false;
        const auto* air = field(states->items().front(), "Name", TagType::string);
        if (!air || air->text() != "minecraft:air") return false;
    }
    return true;
}

bool same_references(const ColumnStructures& saved, const ColumnStructures& fresh) {
    if (saved.references().size() != fresh.references().size()) return false;
    for (const auto& entry : saved.references()) {
        const auto others = fresh.references();
        const auto it = std::ranges::find(others, entry.id, &StructureReference::id);
        if (it == others.end() || it->origins.size() != entry.origins.size()) return false;
        auto a = entry.origins, b = it->origins;
        std::ranges::sort(a);
        std::ranges::sort(b);
        if (a != b) return false;
    }
    return true;
}
} // namespace

bool equivalent(const Tag& a, const Tag& b) {
    if (a.type() != b.type()) return false;
    if (a.type() == TagType::list) {
        if (a.items().size() != b.items().size()) return false;
        for (std::size_t i = 0; i < a.items().size(); ++i)
            if (!equivalent(a.items()[i], b.items()[i])) return false;
        return true;
    }
    if (a.type() != TagType::compound) return a == b;
    if (a.keys().size() != b.keys().size()) return false;
    for (std::size_t i = 0; i < a.keys().size(); ++i) {
        const auto* value = b.find(a.keys()[i]);
        if (!value || !equivalent(a.items()[i], *value)) return false;
    }
    return true;
}

std::expected<PendingStructureColumn, std::string> initial_column(
    const VersionBundle& version, ChunkPos pos, Tag starts, DimensionId dimension) {
    const auto shape = version.shape(dimension);
    auto root = Tag::compound();
    root.set("DataVersion", Tag::int_(version.data_version));
    root.set("Status", Tag::string("minecraft:structure_starts"));
    root.set("xPos", Tag::int_(pos.x));
    root.set("yPos", Tag::int_(shape.min_y >> 4));
    root.set("zPos", Tag::int_(pos.z));
    root.set("LastUpdate", Tag::long_(0));
    root.set("InhabitedTime", Tag::long_(0));
    root.set("Heightmaps", Tag::compound());
    for (const auto* key : {"block_ticks", "fluid_ticks", "block_entities", "entities"})
        root.set(key, Tag::list(TagType::end));
    auto work = Tag::list(TagType::list);
    auto sections = Tag::list(TagType::compound);
    for (int n = 0; n < shape.sections(); ++n) {
        sections.push(air_column((shape.min_y >> 4) + n));
        work.push(Tag::list(TagType::end));
    }
    root.set("sections", std::move(sections));
    root.set("PostProcessing", std::move(work));
    auto& index = root.set("structures", Tag::compound());
    index.set("starts", std::move(starts));
    index.set("References", Tag::compound());
    protocol::Writer encoded;
    protocol::nbt::write_network(encoded, root);
    return PendingStructureColumn::read(version, dimension, pos, encoded.bytes());
}

bool empty_start(const VersionBundle& version, DimensionId dimension,
                 ChunkPos pos, const PendingStructureColumn& source) {
    if (!source.accepts(version.protocol, dimension, pos) || source.status() != "minecraft:structure_starts" ||
        source.structures().starts().empty() || !source.structures().references().empty()) return false;
    protocol::Reader input(source.bytes());
    const auto root = protocol::nbt::read_network(input, {64, PendingStructureColumn::max_bytes, true, 262144, 1024});
    return root && !input.remaining() &&
           stage_header(*root, version.shape(dimension), "minecraft:plains", false, nullptr, pos, true);
}

std::expected<StructureBirth, std::string> continue_column(
    const StructureProgram& program, const VersionBundle& version, std::string_view biome, ChunkPos pos,
    const PendingStructureColumn& source, const StructureProgram::Existing& existing,
    std::span<const BlockState> layers, const Terrain* profile, const ColumnStructures* unplaced) {
    const auto dimension = program.layout().dimension();
    if (!program.matches_terrain(profile)) return std::unexpected("incompatible structure terrain source");
    if (!existing || !source.accepts(version.protocol, dimension, pos) || existing(pos) != source.structures())
        return std::unexpected("wrong saved owner for unfinished structure column");
    const bool starts_only = source.status() == "minecraft:structure_starts";
    const bool references = source.status() == "minecraft:structure_references";
    const bool placed = source.status() == "minecraft:initialize_light";
    const bool terrain = placed || source.status() == "minecraft:carvers";
    if (!terrain && !starts_only && !references && source.status() != "minecraft:biomes")
        return std::unexpected("cannot resume unfinished structure stage " + std::string(source.status()));
    protocol::Reader input(source.bytes());
    auto old = protocol::nbt::read_network(input, {64, PendingStructureColumn::max_bytes, true, 262144, 1024});
    if (!old || input.remaining() ||
        !stage_header(*old, version.shape(dimension), starts_only || references ? "minecraft:plains" : biome,
                      terrain, starts_only || references ? nullptr : profile, pos))
        return std::unexpected("unfinished structure column has additional terrain or pending state");
    if (terrain && !profile && layers.empty()) return std::unexpected("saved terrain needs its original flat layers");
    auto generated = program.column(pos, [&](ChunkPos key) -> std::optional<ColumnStructures> {
        if (key == pos) return {};
        return existing(key);
    });
    if (!generated) return std::unexpected(generated.error());
    if (terrain && !stored_terrain(version, pos, *old, layers, placed ? &*generated : nullptr, dimension, profile))
        return std::unexpected("saved terrain or heightmaps differ from the generated stage");
    const auto& saved = source.structures();
    const auto& actual = generated->index;
    if (!saved && !actual) return generated;
    if (!actual || actual.starts().size() != saved.starts().size() ||
        (starts_only ? !saved.references().empty() : !same_references(saved, actual)))
        return std::unexpected("unfinished structure selection differs from the active source");
    protocol::Reader bytes(actual.bytes());
    auto fresh = protocol::nbt::read_network(bytes, {64, ColumnStructures::max_bytes, true, 262144, 1024});
    if (!fresh || bytes.remaining()) return std::unexpected("invalid regenerated structure metadata");
    const auto* starts = old->find("structures")->find("starts");
    if (!starts || !fresh->find("starts")) return std::unexpected("incomplete start records");
    std::optional<Tag> before;
    if (unplaced && !placed) {
        protocol::Reader earlier(unplaced->bytes());
        auto raw = protocol::nbt::read_network(earlier, {64, ColumnStructures::max_bytes, true, 262144, 1024});
        if (!raw || earlier.remaining() || !raw->find("starts"))
            return std::unexpected("invalid pre-decoration structure metadata");
        before.emplace(*raw->find("starts"));
    }
    std::optional<Tag> adjusted;
    for (const auto& start : saved.starts()) {
        const auto* expected = fresh->find("starts")->find(start.id);
        const auto* original = starts->find(start.id);
        if (!expected || !original) return std::unexpected("unknown saved structure start");
        // A lookup can have incremented the reference count. Preserve the
        // actual record, verifying every other field including the pieces.
        const auto* prior = before ? before->find(start.id) : expected;
        if (!prior) return std::unexpected("unknown pre-decoration structure");
        if (!start.pieces.empty() && (start.pieces.front().id == "minecraft:nebcr" ||
                                       start.pieces.front().id == "minecraft:shstart" ||
                                       start.pieces.front().id == "minecraft:msroom")) {
            // The saved owner may still be at structure_starts while
            // several other columns have already consumed their devices.
            const auto* pending = prior->find("Children");
            const auto* fresh_parts = expected->find("Children");
            const auto* previous = original->find("Children");
            if (!pending || !fresh_parts || !previous || pending->items().size()!=start.pieces.size() ||
                fresh_parts->items().size()!=start.pieces.size() || previous->items().size()!=start.pieces.size())
                return std::unexpected("inconsistent fortress size");
            auto normalized = *prior;
            auto accepted = Tag::list(TagType::compound);
            auto done = Tag::list(TagType::compound);
            for (std::size_t i=0; i<start.pieces.size(); ++i) {
                auto current = pending->items()[i];
                const auto& earlier = previous->items()[i];
                const auto device = start.pieces[i].fortress_device();
                const bool local = device && chunk_of(*device) == pos;
                if (device && !local && !equivalent(current,earlier)) {
                    const bool ready = start.pieces[i].device_placed_value();
                    const auto key = start.pieces[i].device_key();
                    const auto* flag = current.find(key);
                    if (!flag || *flag != Tag::boolean(!ready))
                        return std::unexpected("illegal fortress device change");
                    current.set(key,Tag::boolean(ready));
                }
                accepted.push(std::move(current));
                done.push(local ? fresh_parts->items()[i] : earlier);
            }
            normalized.set("Children",std::move(accepted));
            normalized.set("references",Tag::int_(start.references));
            if (!equivalent(normalized,*original)) return std::unexpected("incompatible saved fortress");
            if (before) {
                if (!adjusted) adjusted.emplace(*starts);
                auto merged = *original;
                merged.set("Children",std::move(done));
                adjusted->set(start.id,std::move(merged));
            }
            continue;
        }
        auto compare = *prior;
        compare.set("references", Tag::int_(start.references));
        if (!equivalent(compare, *original)) return std::unexpected("incompatible saved structure pieces");
        // A rotated ship can miss the column owning its start. In that
        // case decoration here does not move the last neighbouring slice.
        if (start.pieces.size() == 1 && start.pieces.front().id == "minecraft:shipwreck" &&
            !start.pieces.front().box.intersects(pos)) continue;
        if (before && !equivalent(*prior, *expected)) {
            if (!adjusted) adjusted.emplace(*starts);
            auto merged = *expected;
            if (!start.pieces.empty() && (start.pieces.front().id == "minecraft:iglu" ||
                                          start.pieces.front().id == "minecraft:orp")) {
                // An adjoining column may already have settled some
                // children. Preserve each one not touched by this pass.
                const auto* previous = field(*original, "Children", TagType::list);
                const auto* current = field(*expected, "Children", TagType::list);
                if (!previous || !current || previous->items().size() != start.pieces.size() ||
                    current->items().size() != start.pieces.size())
                    return std::unexpected("inconsistent surface template sections");
                auto children = Tag::list(TagType::compound);
                for (std::size_t i = 0; i < start.pieces.size(); ++i) {
                    const auto& piece = start.pieces[i];
                    if (piece.id != start.pieces.front().id)
                        return std::unexpected("mixed surface template sections");
                    children.push((piece.box.intersects(pos) ? current : previous)->items()[i]);
                }
                merged.set("Children", std::move(children));
            }
            adjusted->set(start.id, std::move(merged)).set("references", Tag::int_(start.references));
        }
    }
    if (!starts_only && !adjusted) generated->index = saved;
    else {
        fresh->set("starts", adjusted ? std::move(*adjusted) : *starts);
        protocol::Writer encoded;
        protocol::nbt::write_network(encoded, *fresh);
        auto index = ColumnStructures::read(version, dimension, pos, encoded.bytes());
        if (!index) return std::unexpected(index.error());
        generated->index = std::move(*index);
    }
    return generated;
}
} // namespace circuit::server::jigsaw
