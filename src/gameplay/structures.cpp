// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/structures.hpp>
#include <circuit/contracts/command_storage.hpp>
#include <circuit/protocol/nbt.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <utility>

namespace circuit::gameplay {
namespace {
using namespace contracts;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using Bytes = protocol::Bytes;

// Compute once per immutable index. World digests only need this cached
// value, even when a neighbouring column retains a large unfinished root.
std::uint64_t fingerprint(std::int32_t protocol, std::span<const std::byte> bytes) noexcept {
    std::uint64_t value = 14695981039346656037ULL ^ static_cast<std::uint32_t>(protocol);
    for (auto x : bytes) value = (value ^ std::to_integer<std::uint8_t>(x)) * 1099511628211ULL;
    return value;
}

bool supported(const VersionBundle& bundle, DimensionId dim, ChunkPos pos) {
    constexpr auto limit = world_border / 16;
    return (bundle.protocol == 769 || bundle.protocol == 772) && bundle.rules && bundle.rules->id == portal_rules &&
           dim <= DimensionId::the_end && pos.x >= -limit && pos.x < limit && pos.z >= -limit && pos.z < limit;
}

const Tag* field(const Tag& t, std::string_view key, TagType type) {
    const auto* part = t.find(key);
    return part && part->type() == type ? part : nullptr;
}

bool equal_int(const Tag& t, std::string_view key, std::int32_t expected) {
    const auto* v = field(t, key, TagType::int_);
    return v && v->integer() == expected;
}

std::expected<Tag, std::string> compound(std::span<const std::byte> bytes, std::size_t limit) {
    if (bytes.empty() || bytes.size() > limit) return std::unexpected("invalid structure payload length");
    protocol::Reader reader(bytes);
    auto value = protocol::nbt::read_network(reader, {64, limit, true, 262144, 1024});
    if (!value || reader.remaining() || value->type() != TagType::compound)
        return std::unexpected("malformed structure compound");
    // Do not keep a spelling that would silently change in Anvil output.
    protocol::Writer copy;
    protocol::nbt::write_network(copy, *value);
    if (!std::ranges::equal(bytes, copy.bytes())) return std::unexpected("lossy structure encoding");
    return std::move(*value);
}

bool read_piece(const Tag& t, StructurePiece& piece) {
    const auto* id = field(t, "id", TagType::string);
    const auto* bb = field(t, "BB", TagType::int_array);
    const auto* o = field(t, "O", TagType::int_);
    const auto* depth = field(t, "GD", TagType::int_);
    if (!id || !valid_storage_id(id->text()) || !bb || bb->array().size() != 6 ||
        !o || o->integer() < -1 || o->integer() > 3 || !depth) return false;
    // Cities use GD as a signed branch id, including negative group ids.
    if (id->text()=="minecraft:ecp") {
        const auto* name=field(t,"Template",TagType::string);
        const auto* rot=field(t,"Rot",TagType::string);
        const auto* replace=field(t,"OW",TagType::byte_);
        if (!name || name->text().empty() || !rot || !replace || replace->integer()<0 || replace->integer()>1 ||
            !field(t,"TPX",TagType::int_) || !field(t,"TPY",TagType::int_) || !field(t,"TPZ",TagType::int_) ||
            (rot->text()!="NONE" && rot->text()!="CLOCKWISE_90" && rot->text()!="CLOCKWISE_180" &&
             rot->text()!="COUNTERCLOCKWISE_90")) return false;
    } else if (depth->integer()<0) return false;
    const auto point = [&](std::size_t offset) {
        const auto& a = bb->array();
        return BlockPos{static_cast<std::int32_t>(a[offset]), static_cast<std::int32_t>(a[offset + 1]),
                        static_cast<std::int32_t>(a[offset + 2])};
    };
    piece = {id->text(), {point(0), point(3)}, static_cast<std::int32_t>(o->integer()),
             static_cast<std::int32_t>(depth->integer())};
    if (piece.id == "minecraft:mscorridor") {
        const auto* spiders = field(t,"sc",TagType::byte_);
        const auto* rails = field(t,"hr",TagType::byte_);
        const auto* count = field(t,"Num",TagType::int_);
        const auto length = (piece.orientation&1) ? std::int64_t{piece.box.high.x}-piece.box.low.x :
                                                  std::int64_t{piece.box.high.z}-piece.box.low.z;
        piece.spider_corridor = spiders && spiders->integer()==1 && rails && !rails->integer() &&
            count && count->integer()>=1 && count->integer()<=4 && length==5*count->integer()-1;
    }
    return piece.box.contains(piece.box.low);
}

bool read_start(const Tag& t, ChunkPos pos, StructureStart& start, std::size_t& remaining) {
    if (!valid_storage_id(start.id) || t.type() != TagType::compound) return false;
    const auto* id = field(t, "id", TagType::string);
    if (!id) return false;
    if (id->text() == "INVALID") return t.keys().size() == 1;
    const auto* count = field(t, "references", TagType::int_);
    const auto* list = field(t, "Children", TagType::list);
    if (id->text() != start.id || !equal_int(t, "ChunkX", pos.x) || !equal_int(t, "ChunkZ", pos.z) ||
        !count || count->integer() < 0 || !list || list->element() != TagType::compound ||
        list->items().empty() || list->items().size() > remaining) return false;
    start.references = static_cast<std::int32_t>(count->integer());
    remaining -= list->items().size();
    start.pieces.reserve(list->items().size());
    for (const auto& piece : list->items())
        if (!read_piece(piece, start.pieces.emplace_back())) return false;
    return true;
}

bool read_references(const Tag& value, ChunkPos pos, StructureReference& refs) {
    constexpr auto radius = ColumnStructures::radius;
    constexpr auto width = 2 * radius + 1;
    std::bitset<width * width> seen;
    if (!valid_storage_id(refs.id) || value.type() != TagType::long_array || value.array().size() > seen.size())
        return false;
    refs.origins.reserve(value.array().size());
    for (const auto word : value.array()) {
        // Anvil puts x in the low word and z in the high word.
        const ChunkPos origin{std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(word)),
                              std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(word >> 32))};
        const auto x = std::int64_t{origin.x} - pos.x + radius;
        const auto z = std::int64_t{origin.z} - pos.z + radius;
        if (x < 0 || x >= width || z < 0 || z >= width) return false;
        const auto index = static_cast<std::size_t>(z * width + x);
        if (seen.test(index)) return false;
        seen.set(index);
        refs.origins.push_back(origin);
    }
    return true;
}
} // namespace

bool StructureStart::contains(contracts::BlockPos p) const noexcept {
    return std::ranges::any_of(pieces, [&](const auto& piece) { return piece.box.contains(p); });
}

struct ColumnStructures::Data {
    std::int32_t protocol;
    DimensionId dimension;
    ChunkPos pos;
    Bytes bytes;
    std::uint64_t digest{};
    std::vector<StructureStart> starts;
    std::vector<StructureReference> references;
};

std::expected<ColumnStructures, std::string> ColumnStructures::read(
    const VersionBundle& bundle, DimensionId dim, ChunkPos pos, std::span<const std::byte> bytes) {
    if (!supported(bundle, dim, pos)) return std::unexpected("invalid structure owner or rules");
    auto root = compound(bytes, max_bytes);
    if (!root) return std::unexpected(root.error());
    const auto* starts = field(*root, "starts", TagType::compound);
    const auto* refs = field(*root, "References", TagType::compound);
    if (!starts || !refs || root->keys().size() != 2 ||
        starts->keys().size() > max_keys || refs->keys().size() > max_keys)
        return std::unexpected("invalid structure index");
    if (starts->keys().empty() && refs->keys().empty()) return ColumnStructures{};
    auto out = std::make_shared<Data>();
    out->protocol = bundle.protocol;
    out->dimension = dim;
    out->pos = pos;
    std::size_t left = max_pieces;
    for (std::size_t i = 0; i < starts->keys().size(); ++i) {
        auto& start = out->starts.emplace_back();
        start.id = starts->keys()[i];
        if (!read_start(starts->items()[i], pos, start, left))
            return std::unexpected("invalid start or piece for " + start.id);
    }
    for (std::size_t i = 0; i < refs->keys().size(); ++i) {
        auto& entry = out->references.emplace_back();
        entry.id = refs->keys()[i];
        if (!read_references(refs->items()[i], pos, entry))
            return std::unexpected("invalid structure references for " + entry.id);
    }
    out->digest = fingerprint(bundle.protocol, bytes);
    out->bytes.assign(bytes.begin(), bytes.end());
    ColumnStructures result;
    result.data_ = std::move(out);
    return result;
}

std::uint64_t ColumnStructures::digest() const noexcept { return data_ ? data_->digest : 0; }
bool ColumnStructures::accepts(std::int32_t protocol, DimensionId dim, ChunkPos pos) const noexcept {
    return !data_ || (data_->protocol == protocol && data_->dimension == dim && data_->pos == pos);
}
std::span<const std::byte> ColumnStructures::bytes() const noexcept {
    return data_ ? std::span{data_->bytes} : std::span<const std::byte>{};
}
std::span<const StructureStart> ColumnStructures::starts() const noexcept {
    return data_ ? std::span{data_->starts} : std::span<const StructureStart>{};
}
std::span<const StructureReference> ColumnStructures::references() const noexcept {
    return data_ ? std::span{data_->references} : std::span<const StructureReference>{};
}
const StructureStart* ColumnStructures::start(std::string_view id) const noexcept {
    for (const auto& source : starts()) if (source.id == id) return &source;
    return nullptr;
}
bool ColumnStructures::operator==(const ColumnStructures& other) const noexcept {
    return data_ == other.data_ || (data_ && other.data_ &&
            other.accepts(data_->protocol, data_->dimension, data_->pos) && data_->bytes == other.data_->bytes);
}

std::expected<ColumnStructures, std::string> ColumnStructures::claim(
    const VersionBundle& bundle, const MapTarget& target) const {
    if (!data_ || data_->protocol != bundle.protocol || data_->pos != target.origin)
        return std::unexpected("incompatible survey column");
    const auto* record = start(target.structure);
    if (!record || !record->valid() || record->references)
        return std::unexpected("unavailable survey site");
    auto root = compound(bytes(), max_bytes);
    if (!root) return std::unexpected(root.error());
    auto all = *root->find("starts");
    auto entry = *all.find(target.structure);
    entry.set("references", Tag::int_(1));
    all.set(target.structure, std::move(entry));
    root->set("starts", std::move(all));
    protocol::Writer encoded;
    protocol::nbt::write_network(encoded, *root);
    if (encoded.bytes().size() != bytes().size()) return std::unexpected("lossy survey adjustment");
    return read(bundle, data_->dimension, data_->pos, encoded.bytes());
}

std::expected<ColumnStructures, std::string> ColumnStructures::shift_ships(
    const VersionBundle& bundle, const std::map<std::string, std::int32_t>& heights) const {
    if (!data_ || data_->protocol != bundle.protocol || heights.empty() || heights.size() > max_keys)
        return std::unexpected("invalid structure height adjustment");
    auto root = compound(bytes(), max_bytes);
    if (!root) return std::unexpected(root.error());
    auto states = *root->find("starts");
    const auto shape = bundle.shape(data_->dimension);
    for (const auto& [id, y] : heights) {
        const auto* entry = start(id);
        if (!entry || entry->pieces.size() != 1 || entry->pieces.front().id != "minecraft:shipwreck" ||
            y < shape.min_y - 48 || y > shape.min_y + shape.height)
            return std::unexpected("invalid neighbouring ship or height");
        const auto& box = entry->pieces.front().box;
        const auto delta = std::int64_t{box.high.y} - box.low.y;
        if (delta < 0 || delta >= 48) return std::unexpected("invalid ship size");
        auto saved = *states.find(id);
        auto child = saved.find("Children")->items().front();
        if (!equal_int(child, "TPY", box.low.y))
            return std::unexpected("inconsistent ship height");
        child.set("TPY", Tag::int_(y));
        child.set("BB", Tag::int_array({box.low.x, y, box.low.z,
                  box.high.x, y + static_cast<std::int32_t>(delta), box.high.z}));
        auto children = Tag::list(TagType::compound);
        children.push(std::move(child));
        saved.set("Children", std::move(children));
        states.set(id, std::move(saved));
    }
    root->set("starts", std::move(states));
    protocol::Writer encoded;
    protocol::nbt::write_network(encoded, *root);
    if (encoded.bytes().size() != bytes().size()) return std::unexpected("lossy ship adjustment");
    return read(bundle, data_->dimension, data_->pos, encoded.bytes());
}

std::expected<ColumnStructures, std::string> ColumnStructures::settle_igloos(
    const VersionBundle& bundle, const IglooHeights& heights) const {
    if (!data_ || data_->protocol != bundle.protocol || heights.empty() || heights.size() > max_keys)
        return std::unexpected("invalid igloo height adjustment");
    auto root = compound(bytes(), max_bytes);
    if (!root) return std::unexpected(root.error());
    auto states = *root->find("starts");
    const auto shape = bundle.shape(data_->dimension);
    for (const auto& [id, levels] : heights) {
        const auto* entry = start(id);
        const auto count = levels.size();
        if (!entry || (count != 1 && (count < 5 || count > 12)) || entry->pieces.size() != count)
            return std::unexpected("invalid igloo section count");
        auto saved = *states.find(id);
        auto children = Tag::list(TagType::compound);
        std::optional<int> offset;
        for (std::size_t i = 0; i < count; ++i) {
            const auto& piece = entry->pieces[i];
            const auto& box = piece.box;
            const bool roof = i + 1 == count;
            const int height = roof ? 5 : i == 0 ? 6 : 3;
            const int start_y = 90 - 3 * static_cast<int>(roof ? 0 : i == 0 ? count : i);
            const auto name = roof ? "minecraft:igloo/top" :
                i == 0 ? "minecraft:igloo/bottom" : "minecraft:igloo/middle";
            auto child = saved.find("Children")->items()[i];
            const auto* part = field(child, "Template", TagType::string);
            if (!part || part->text() != name || piece.id != "minecraft:iglu" ||
                std::int64_t{box.high.y} - box.low.y != height - 1 || !equal_int(child, "TPY", start_y))
                return std::unexpected("invalid igloo section");
            const auto y = levels[i];
            // Every decorated section uses the same front step. A box
            // cannot return to its marker, or disagree with an earlier slice.
            if (y != box.low.y && box.low.y != start_y) return std::unexpected("moved settled igloo");
            if (y != start_y) {
                const auto delta = std::int64_t{y} - start_y;
                if (delta + 90 < shape.min_y - 1 || delta + 90 >= shape.min_y + shape.height ||
                    (offset && delta != *offset)) return std::unexpected("inconsistent igloo heights");
                offset = static_cast<int>(delta);
            }
            if (y != box.low.y)
                child.set("BB", Tag::int_array({box.low.x, y, box.low.z, box.high.x, y + height - 1, box.high.z}));
            children.push(std::move(child));
        }
        saved.set("Children", std::move(children));
        states.set(id, std::move(saved));
    }
    root->set("starts", std::move(states));
    protocol::Writer encoded;
    protocol::nbt::write_network(encoded, *root);
    if (encoded.bytes().size() != bytes().size()) return std::unexpected("lossy igloo adjustment");
    return read(bundle, data_->dimension, data_->pos, encoded.bytes());
}

std::expected<ColumnStructures, std::string> ColumnStructures::settle_ruins(
    const VersionBundle& bundle, const RuinHeights& heights) const {
    if (!data_ || data_->protocol != bundle.protocol || heights.empty() || heights.size() > max_keys)
        return std::unexpected("invalid ocean ruin height adjustment");
    auto root = compound(bytes(), max_bytes);
    if (!root) return std::unexpected(root.error());
    auto states = *root->find("starts");
    const auto shape = bundle.shape(data_->dimension);
    for (const auto& [id, levels] : heights) {
        const auto* entry = start(id);
        const auto count = levels.size();
        if (!entry || count == 0 || count > max_ruin_pieces || entry->pieces.size() != count)
            return std::unexpected("invalid ocean ruin section count");
        auto saved = *states.find(id);
        auto children = Tag::list(TagType::compound);
        bool cold{}, clustered{};
        for (std::size_t i = 0; i < count; ++i) {
            auto child = saved.find("Children")->items()[i];
            const auto* site = field(child, "Template", TagType::string);
            const auto* biome = field(child, "BiomeType", TagType::string);
            const auto* large = field(child, "IsLarge", TagType::byte_);
            const auto* wear = field(child, "Integrity", TagType::float_);
            if (!biome || !large || !wear || !site || !site->text().starts_with("minecraft:underwater_ruin/"))
                return std::unexpected("invalid ocean ruin template fields");
            if (!i) {
                cold = biome->text() == "COLD";
                clustered = large->integer() == 1;
                if (count % (cold ? 3 : 1) || count / (cold ? 3 : 1) > (clustered ? 9u : 1u))
                    return std::unexpected("invalid ocean ruin layers");
            }
            const auto& piece = entry->pieces[i];
            const auto& box = piece.box;
            const bool big = clustered && i < (cold ? 3u : 1u);
            const auto height = big ? 16 : 7;
            const auto layer = cold ? i % 3 : 0;
            const auto integrity = layer == 2 ? 0.5f : layer == 1 ? 0.7f : big ? 0.9f : 0.8f;
            const auto y = levels[i];
            if (piece.id != "minecraft:orp" || !equal_int(child, "TPY", box.low.y) ||
                biome->text() != (cold ? "COLD" : "WARM") || large->integer() != int(big) ||
                wear->real() != integrity || std::int64_t{box.high.y} - box.low.y != height - 1 ||
                (y != 90 && (y < shape.min_y || y > shape.min_y + shape.height)))
                return std::unexpected("invalid ocean ruin layer or height");
            if (y != box.low.y) {
                child.set("TPY", Tag::int_(y));
                child.set("BB", Tag::int_array({box.low.x, y, box.low.z, box.high.x, y + height - 1, box.high.z}));
            }
            children.push(std::move(child));
        }
        saved.set("Children", std::move(children));
        states.set(id, std::move(saved));
    }
    root->set("starts", std::move(states));
    protocol::Writer encoded;
    protocol::nbt::write_network(encoded, *root);
    if (encoded.bytes().size() != bytes().size()) return std::unexpected("lossy ocean ruin adjustment");
    return read(bundle, data_->dimension, data_->pos, encoded.bytes());
}

std::optional<BlockPos> StructurePiece::fortress_device() const noexcept {
    if (orientation < 0 || orientation > 3) return {};
    const auto& [a,b] = box;
    const bool across = orientation & 1;
    struct Device { int width, height, length, x, y, z; };
    Device d{};
    if (spider_corridor && id == "minecraft:mscorridor") {
        const auto length = across ? std::int64_t{b.x}-a.x+1 : std::int64_t{b.z}-a.z+1;
        if (length<5 || length>20 || length%5) return {};
        d = {3,3,static_cast<int>(length),1,0,2};
    }
    else if (id == "minecraft:shpr") d = {11,8,16,5,3,6};
    else if (id == "minecraft:shcc") d = {5,5,7,3,2,3};
    else if (id == "minecraft:nemt") d = {7,8,9,3,5,5};
    else if (id == "minecraft:nescrt") d = {5,7,5,1,2,3};
    else if (id == "minecraft:nesclt") d = {5,7,5,3,2,3};
    else return {};
    if (std::int64_t(b.x)-a.x != (across ? d.length : d.width)-1 ||
        std::int64_t(b.z)-a.z != (across ? d.width : d.length)-1 ||
        std::int64_t(b.y)-a.y != d.height-1) return {};
    return BlockPos{across ? (orientation == 1 ? b.x-d.z : a.x+d.z) : a.x+d.x,
                    a.y+d.y, across ? a.z+d.x : (orientation == 2 ? b.z-d.z : a.z+d.z)};
}

std::expected<ColumnStructures,std::string> ColumnStructures::settle_devices(
    const VersionBundle& bundle, const Devices& devices, ChunkPos target) const {
    if (!data_ || data_->protocol != bundle.protocol || devices.empty() || devices.size()>max_keys)
        return std::unexpected("invalid fortress adjustment");
    auto root = compound(bytes(),max_bytes);
    if (!root) return std::unexpected(root.error());
    auto starts = *root->find("starts");
    for (const auto& [id,indices] : devices) {
        const auto* entry = start(id);
        if (!entry || indices.empty() || indices.size() > entry->pieces.size())
            return std::unexpected("invalid fortress device count");
        auto record = *starts.find(id);
        auto children = Tag::list(TagType::compound);
        std::size_t next{};
        for (std::size_t i=0; i<entry->pieces.size(); ++i) {
            auto child = record.find("Children")->items()[i];
            if (next < indices.size() && indices[next] == i) {
                const auto& piece = entry->pieces[i];
                const auto point = piece.fortress_device();
                const bool ready = piece.device_placed_value();
                const auto key = piece.device_key();
                const auto* flag = field(child,key,TagType::byte_);
                if (!point || chunk_of(*point) != target || !flag || flag->integer() != !ready)
                    return std::unexpected("wrong or repeated fortress device placement");
                child.set(key,Tag::boolean(ready));
                ++next;
            }
            children.push(std::move(child));
        }
        if (next != indices.size()) return std::unexpected("unordered fortress device indices");
        record.set("Children",std::move(children));
        starts.set(id,std::move(record));
    }
    root->set("starts",std::move(starts));
    protocol::Writer encoded;
    protocol::nbt::write_network(encoded,*root);
    if (encoded.bytes().size() != bytes().size()) return std::unexpected("lossy fortress edit");
    return read(bundle,data_->dimension,data_->pos,encoded.bytes());
}

struct PendingStructureColumn::Data {
    std::int32_t protocol{};
    DimensionId dimension{};
    ChunkPos pos{};
    ColumnStructures structures;
    std::string status;
    Bytes bytes;
    std::uint64_t digest{};
};

std::expected<PendingStructureColumn, std::string> PendingStructureColumn::read(
    const VersionBundle& bundle, DimensionId dim, ChunkPos pos, std::span<const std::byte> bytes) {
    if (!supported(bundle, dim, pos)) return std::unexpected("invalid pending column owner or rules");
    auto root = compound(bytes, max_bytes);
    if (!root) return std::unexpected(root.error());
    static constexpr std::string_view stages[]{"minecraft:empty", "minecraft:structure_starts", "minecraft:structure_references",
        "minecraft:biomes", "minecraft:noise", "minecraft:surface", "minecraft:carvers", "minecraft:features",
        "minecraft:initialize_light", "minecraft:light", "minecraft:spawn"};
    const auto* status = field(*root, "Status", TagType::string);
    const auto* source = field(*root, "structures", TagType::compound);
    if (!equal_int(*root, "DataVersion", bundle.data_version) || !equal_int(*root, "xPos", pos.x) ||
        !equal_int(*root, "zPos", pos.z) || !status || !std::ranges::contains(stages, status->text()) ||
        (root->find("structures") && !source))
        return std::unexpected("inconsistent pending structure column");
    PendingStructureColumn result;
    auto data = std::make_shared<Data>();
    if (source && !source->keys().empty()) {
        protocol::Writer encoded;
        protocol::nbt::write_network(encoded, *source);
        auto structures = ColumnStructures::read(bundle, dim, pos, encoded.bytes());
        if (!structures) return std::unexpected(structures.error());
        data->structures = std::move(*structures);
    }
    if (data->structures && status->text() == "minecraft:empty")
        return std::unexpected("an empty column cannot own structure starts or references");
    data->protocol = bundle.protocol;
    data->dimension = dim;
    data->pos = pos;
    data->status = status->text();
    data->digest = fingerprint(bundle.protocol, bytes);
    data->bytes.assign(bytes.begin(), bytes.end());
    result.data_ = std::move(data);
    return result;
}

std::expected<PendingStructureColumn, std::string> PendingStructureColumn::with_index(
    const VersionBundle& bundle, const ColumnStructures& updated) const {
    if (!data_ || bundle.protocol != data_->protocol || !updated.accepts(bundle.protocol, data_->dimension, data_->pos) ||
        !data_->structures || updated.bytes().size() != data_->structures.bytes().size())
        return std::unexpected("invalid pending structure adjustment");
    auto root = compound(bytes(), max_bytes);
    auto next = compound(updated.bytes(), ColumnStructures::max_bytes);
    if (!root || !next) return std::unexpected("invalid pending structure payload");
    root->set("structures", std::move(*next));
    protocol::Writer encoded;
    protocol::nbt::write_network(encoded, *root);
    if (encoded.bytes().size() != bytes().size()) return std::unexpected("lossy pending adjustment");
    return read(bundle, data_->dimension, data_->pos, encoded.bytes());
}

std::uint64_t PendingStructureColumn::digest() const noexcept { return data_ ? data_->digest : 0; }
bool PendingStructureColumn::accepts(std::int32_t protocol, DimensionId dim, ChunkPos pos) const noexcept {
    return data_ && data_->protocol == protocol && data_->dimension == dim && data_->pos == pos;
}
std::string_view PendingStructureColumn::status() const noexcept {
    return data_ ? std::string_view{data_->status} : std::string_view{};
}
std::span<const std::byte> PendingStructureColumn::bytes() const noexcept {
    return data_ ? std::span{data_->bytes} : std::span<const std::byte>{};
}
const ColumnStructures& PendingStructureColumn::structures() const noexcept {
    static const ColumnStructures empty{};
    return data_ ? data_->structures : empty;
}
bool PendingStructureColumn::operator==(const PendingStructureColumn& other) const noexcept {
    return data_ == other.data_ || (data_ && other.accepts(data_->protocol, data_->dimension, data_->pos) &&
                                   data_->bytes == other.data_->bytes);
}
} // namespace circuit::gameplay
