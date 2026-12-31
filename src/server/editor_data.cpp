// SPDX-License-Identifier: AGPL-3.0-only
#include "editor_data.hpp"
#include "entity_data.hpp"
#include "structure_resource.hpp"
#include <circuit/evidence/content.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/editor_cell.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/protocol/nbt_text.hpp>
#include <circuit/server/anvil.hpp>
#include <zlib.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <limits>
#include <mutex>
#include <unordered_map>

namespace circuit::server {
namespace {
using contracts::BlockPos;
using contracts::editor::Jigsaw;
using contracts::editor::Mirror;
using contracts::editor::Mode;
using contracts::editor::Record;
using contracts::editor::Rotation;
using contracts::editor::Structure;
using contracts::editor::Template;
using gameplay::BlockState;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

constexpr std::array<std::string_view, 4> modes{"SAVE", "LOAD", "CORNER", "DATA"};
constexpr std::array<std::string_view, 3> mirrors{"NONE", "LEFT_RIGHT", "FRONT_BACK"};
constexpr std::array<std::string_view, 4> rotations{"NONE", "CLOCKWISE_90", "CLOCKWISE_180", "COUNTERCLOCKWISE_90"};

// The game reads any number for a field and rounds it down.
std::optional<double> number(const Tag& tag, std::string_view key) {
    const auto* v = tag.find(key);
    if (!v) return {};
    switch (v->type()) {
    case TagType::byte_: case TagType::short_: case TagType::int_: case TagType::long_: return static_cast<double>(v->integer());
    case TagType::float_: case TagType::double_: return v->real();
    default: return {};
    }
}
std::int64_t whole(const Tag& tag, std::string_view key, std::int64_t missing = 0) {
    const auto* v = tag.find(key);
    if (v && v->type() == TagType::long_) return v->integer();
    const auto n = number(tag, key);
    if (!n) return missing;
    if (std::isnan(*n)) return 0;
    return static_cast<std::int64_t>(std::clamp(std::floor(*n), -9.2e18, 9.2e18));
}
std::int32_t bounded(const Tag& tag, std::string_view key, std::int32_t missing, std::int32_t low, std::int32_t high) {
    return static_cast<std::int32_t>(std::clamp<std::int64_t>(static_cast<std::int32_t>(whole(tag, key, missing)), low, high));
}
bool flag(const Tag& tag, std::string_view key, bool missing) {
    return static_cast<std::int8_t>(whole(tag, key, missing)) != 0;
}
std::string text(const Tag& tag, std::string_view key, std::string_view missing = {}) {
    const auto* v = tag.find(key);
    return std::string(v && v->type() == TagType::string ? std::string_view(v->text()) : missing);
}
template <class E, std::size_t N>
E named(const Tag& tag, std::string_view key, const std::array<std::string_view, N>& names, E missing) {
    const auto it = std::ranges::find(names, text(tag, key));
    return it == names.end() ? missing : static_cast<E>(it - names.begin());
}

// Whether Circuit keeps everything the tag says.
bool plain(const Tag& tag) {
    const auto* c = tag.find("components");
    return !c || (c->type() == TagType::compound && c->keys().empty());
}

contracts::Blob pack(const Tag& tag) {
    protocol::Writer w;
    protocol::nbt::write_network(w, tag);
    return contracts::Blob(w.take());
}
std::optional<Tag> unpack(const contracts::Blob& blob) {
    protocol::Reader r(blob.bytes());
    auto tag = protocol::nbt::read_network(r);
    if (!tag || r.remaining() || tag->type() != TagType::compound) return {};
    return std::move(*tag);
}

Tag doubles(std::initializer_list<double> values) {
    auto list = Tag::list(TagType::double_);
    for (const auto v : values) list.push(Tag::double_(v));
    return list;
}
Tag integers(std::initializer_list<std::int32_t> values) {
    auto list = Tag::list(TagType::int_);
    for (const auto v : values) list.push(Tag::int_(v));
    return list;
}
} // namespace

Tag editor_data(const Record& record, int protocol, std::optional<BlockPos> pos) {
    auto t = Tag::compound();
    if (const auto* s = record.structure()) {
        t.set("author", Tag::string(s->author));
        t.set("ignoreEntities", Tag::boolean(s->ignore_entities));
        t.set("integrity", Tag::float_(s->integrity));
        t.set("metadata", Tag::string(s->metadata));
        t.set("mirror", Tag::string(std::string(mirrors[static_cast<std::size_t>(s->mirror)])));
        t.set("mode", Tag::string(std::string(modes[static_cast<std::size_t>(s->mode)])));
        t.set("name", Tag::string(s->name));
        t.set("posX", Tag::int_(s->offset.x));
        t.set("posY", Tag::int_(s->offset.y));
        t.set("posZ", Tag::int_(s->offset.z));
        t.set("powered", Tag::boolean(s->powered));
        t.set("rotation", Tag::string(std::string(rotations[static_cast<std::size_t>(s->rotation)])));
        t.set("seed", Tag::long_(s->seed));
        t.set("showair", Tag::boolean(s->show_air));
        t.set("showboundingbox", Tag::boolean(s->show_box));
        t.set("sizeX", Tag::int_(s->size.x));
        t.set("sizeY", Tag::int_(s->size.y));
        t.set("sizeZ", Tag::int_(s->size.z));
        if (protocol != 769) t.set("strict", Tag::boolean(s->strict));
    } else if (const auto* j = record.jigsaw()) {
        t.set("final_state", Tag::string(j->final_state));
        t.set("joint", Tag::string(j->rollable ? "rollable" : "aligned"));
        t.set("name", Tag::string(j->name));
        t.set("placement_priority", Tag::int_(j->placement));
        t.set("pool", Tag::string(j->pool));
        t.set("selection_priority", Tag::int_(j->selection));
        t.set("target", Tag::string(j->target));
    }
    if (pos) {
        t.set("id", Tag::string(record.jigsaw() ? "minecraft:jigsaw" : "minecraft:structure_block"));
        t.set("x", Tag::int_(pos->x));
        t.set("y", Tag::int_(pos->y));
        t.set("z", Tag::int_(pos->z));
        if (protocol != 769) t.set("components", Tag::compound());
    }
    return t;
}

std::optional<Record> read_editor_data(const Tag& tag, BlockState state, int protocol, bool keep_mode) {
    using namespace contracts::editor;
    if (tag.type() != TagType::compound || !plain(tag)) return {};
    const bool old = protocol == 769;
    switch (gameplay::editor_cell::kind(state)) {
    case gameplay::editor_cell::Kind::structure: {
        Structure s;
        s.name = text(tag, "name");
        if (!s.name.empty()) s.name = resource_name(s.name).value_or("");
        s.author = text(tag, "author");
        s.metadata = text(tag, "metadata");
        // A command can supply more bytes than a saved NBT string holds.
        if (!protocol::nbt::encodable(s.author) || !protocol::nbt::encodable(s.metadata)) return {};
        s.offset = {bounded(tag, "posX", 0, -max_offset, max_offset), bounded(tag, "posY", old ? 0 : 1, -max_offset, max_offset),
                    bounded(tag, "posZ", 0, -max_offset, max_offset)};
        s.size = {bounded(tag, "sizeX", 0, 0, max_side), bounded(tag, "sizeY", 0, 0, max_side), bounded(tag, "sizeZ", 0, 0, max_side)};
        s.mode = keep_mode ? gameplay::editor_cell::mode(state) : named(tag, "mode", modes, Mode::data);
        s.mirror = named(tag, "mirror", mirrors, Mirror::none);
        s.rotation = named(tag, "rotation", rotations, Rotation::none);
        s.integrity = static_cast<float>(number(tag, "integrity").value_or(1));
        s.seed = whole(tag, "seed");
        s.ignore_entities = flag(tag, "ignoreEntities", !old);
        s.powered = flag(tag, "powered", false);
        s.show_air = flag(tag, "showair", false);
        s.show_box = flag(tag, "showboundingbox", !old);
        s.strict = !old && flag(tag, "strict", false);
        Record r(std::move(s));
        return r.valid() ? std::optional(std::move(r)) : std::nullopt;
    }
    case gameplay::editor_cell::Kind::jigsaw: {
        Jigsaw j;
        for (const auto& [key, field] : std::initializer_list<std::pair<std::string_view, std::string*>>{
                 {"name", &j.name}, {"target", &j.target}, {"pool", &j.pool}}) {
            const auto given = resource_name(text(tag, key, old ? "" : "minecraft:empty"));
            if (!given && old) return {};
            *field = given.value_or("minecraft:empty");
        }
        j.final_state = text(tag, "final_state", old ? "" : "minecraft:air");
        const auto joint = text(tag, "joint");
        const auto front = gameplay::editor_cell::front(state);
        j.rollable = joint == "rollable" ||
            (joint != "aligned" && (front == contracts::Direction::up || front == contracts::Direction::down));
        j.selection = static_cast<std::int32_t>(whole(tag, "selection_priority"));
        j.placement = static_cast<std::int32_t>(whole(tag, "placement_priority"));
        if (!protocol::nbt::encodable(j.final_state)) return {};
        Record r(std::move(j));
        return r.valid() ? std::optional(std::move(r)) : std::nullopt;
    }
    case gameplay::editor_cell::Kind::none: break;
    }
    return {};
}

std::expected<Template, std::string> read_template_file(const contracts::VersionBundle& bundle, std::string_view bytes) {
    using namespace template_nbt;
    auto root = read_saved_root(bytes);
    if (!root) return std::unexpected(root.error());
    const auto* version = root->find("DataVersion");
    // The recorded lab pack ships its 1.21.4 templates to both releases.
    // Resolve every state against the destination registry below.
    if (!version || version->type() != TagType::int_ ||
        (version->integer() != bundle.data_version && !(bundle.protocol == 772 && version->integer() == 4189)))
        return std::unexpected("template data version does not match this world");
    const auto release = bundle.schema.content_release;
    Template out;
    const auto* author = root->find("author");
    out.author = author && author->type() == TagType::string ? author->text() : "?";
    const auto size = coordinates(root->find("size"));
    if (!size || size->x < 0 || size->y < 0 || size->z < 0) return std::unexpected("invalid template size");
    out.size = *size;
    const auto palette = [&](const Tag* list) -> bool {
        if (!list_of(list, TagType::compound) || list->items().size() > 65535) return false;
        auto& states = out.palettes.emplace_back();
        for (const auto& entry : list->items()) {
            const auto* name = entry.find("Name");
            const auto block = name && name->type() == TagType::string ? gameplay::registry::find_block(release, name->text()) : std::nullopt;
            std::vector<gameplay::registry::Property> values;
            if (const auto* p = entry.find("Properties"); p && p->type() == TagType::compound)
                for (std::size_t i = 0; i < p->keys().size(); ++i)
                    if (p->items()[i].type() == TagType::string) values.emplace_back(p->keys()[i], p->items()[i].text());
            const auto raw = block ? gameplay::registry::state_of(*block, values) : std::nullopt;
            if (!raw) return false;
            states.push_back(gameplay::physics::modeled_state_of(*raw).value_or(BlockState::registered(*raw)).raw());
        }
        return true;
    };
    if (const auto* many = root->find("palettes")) {
        if (!list_of(many, TagType::list) || many->items().empty() || many->items().size() > 64) return std::unexpected("invalid palettes");
        for (const auto& one : many->items()) if (!palette(&one)) return std::unexpected("invalid palette");
    } else if (!palette(root->find("palette"))) return std::unexpected("invalid palette");
    const auto* blocks = root->find("blocks");
    if (!list_of(blocks, TagType::compound) || blocks->items().size() > Template::max_cells) return std::unexpected("invalid blocks");
    std::vector<Template::Cell> groups[3];
    const auto& first = out.palettes.front();
    for (const auto& b : blocks->items()) {
        const auto at = coordinates(b.find("pos"));
        const auto* index = b.find("state");
        if (!at || !inside(*at, out.size) || at->x > 65535 || at->y > 65535 || at->z > 65535 || !index || index->type() != TagType::int_ ||
            index->integer() < 0 || static_cast<std::size_t>(index->integer()) >= first.size()) return std::unexpected("invalid block");
        Template::Cell c{static_cast<std::uint16_t>(at->x), static_cast<std::uint16_t>(at->y), static_cast<std::uint16_t>(at->z),
                         static_cast<std::uint16_t>(index->integer()), 0};
        if (const auto* data = b.find("nbt"); data && data->type() == TagType::compound) {
            out.data.push_back(pack(protocol::nbt::canonical(*data)));
            c.data = static_cast<std::uint32_t>(out.data.size());
        }
        const auto raw = gameplay::physics::registry_state_of(BlockState::decode(first[c.state]).value());
        groups[c.data ? 2 : raw && gameplay::registry::collision(*raw) == gameplay::registry::Collision::full ? 0 : 1].push_back(c);
    }
    for (auto& g : groups) {
        std::ranges::stable_sort(g, {}, [](const Template::Cell& c) { return std::tuple(c.y, c.x, c.z); });
        out.cells.insert(out.cells.end(), g.begin(), g.end());
    }
    if (const auto* list = root->find("entities"); list && list_of(list, TagType::compound)) {
        if (list->items().size() > Template::max_actors) return std::unexpected("too many entities");
        for (const auto& e : list->items()) {
            const auto* pos = e.find("pos");
            const auto cell = coordinates(e.find("blockPos"));
            const auto* data = e.find("nbt");
            if (!pos || !list_of(pos, TagType::double_) || pos->items().size() != 3 || !cell || !data || data->type() != TagType::compound) continue;
            out.actors.push_back({{pos->items()[0].real(), pos->items()[1].real(), pos->items()[2].real()}, *cell, pack(protocol::nbt::canonical(*data))});
        }
    }
    if (!out.valid()) return std::unexpected("invalid template");
    return out;
}

std::expected<std::string, std::string> write_template_file(const contracts::VersionBundle& bundle, const Template& t) {
    const auto palette = [](const std::vector<std::uint32_t>& states) {
        auto list = Tag::list(TagType::compound);
        for (const auto raw : states) {
            const auto id = gameplay::physics::registry_state_of(BlockState::decode(raw).value());
            const auto block = id ? gameplay::registry::block_of(*id) : std::nullopt;
            if (!block) throw std::invalid_argument("template block without a name"); // no valid state lacks one
            auto entry = Tag::compound();
            const auto values = gameplay::registry::properties(*id);
            if (!values.empty()) {
                auto p = Tag::compound();
                for (const auto& [key, value] : values) p.set(key, Tag::string(value));
                entry.set("Properties", std::move(p));
            }
            entry.set("Name", Tag::string("minecraft:" + std::string(gameplay::registry::game_name(*block))));
            list.push(std::move(entry));
        }
        return list;
    };
    auto root = Tag::compound();
    root.set("size", integers({t.size.x, t.size.y, t.size.z}));
    auto entities = Tag::list(TagType::compound);
    for (const auto& a : t.actors) {
        auto data = unpack(a.data);
        if (!data) return std::unexpected("invalid entity in a template");
        auto e = Tag::compound();
        e.set("nbt", std::move(*data));
        e.set("blockPos", integers({a.cell.x, a.cell.y, a.cell.z}));
        e.set("pos", doubles({a.at.x, a.at.y, a.at.z}));
        entities.push(std::move(e));
    }
    root.set("entities", std::move(entities));
    auto blocks = Tag::list(TagType::compound);
    for (const auto& c : t.cells) {
        auto b = Tag::compound();
        if (c.data) {
            auto data = unpack(t.data[c.data - 1]);
            if (!data) return std::unexpected("invalid block contents in a template");
            b.set("nbt", std::move(*data));
        }
        b.set("pos", integers({c.x, c.y, c.z}));
        b.set("state", Tag::int_(c.state));
        blocks.push(std::move(b));
    }
    root.set("blocks", std::move(blocks));
    if (t.palettes.size() > 1) {
        auto many = Tag::list(TagType::list);
        for (const auto& p : t.palettes) many.push(palette(p));
        root.set("palettes", std::move(many));
    } else root.set("palette", palette(t.palettes.empty() ? std::vector<std::uint32_t>{} : t.palettes.front()));
    if (!t.author.empty() && t.author != "?") root.set("author", Tag::string(t.author));
    root.set("DataVersion", Tag::int_(bundle.data_version));
    protocol::Writer w;
    protocol::nbt::write_named(w, "", root);
    const auto raw = w.take();
    if (raw.size() > template_nbt::max_template_file) return std::unexpected("the structure is too large for a file");
    z_stream z{};
    if (deflateInit2(&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        return std::unexpected("cannot compress the template");
    std::string out(deflateBound(&z, static_cast<uLong>(raw.size())) + 32, '\0');
    z.next_in = reinterpret_cast<Bytef*>(const_cast<std::byte*>(raw.data()));
    z.avail_in = static_cast<uInt>(raw.size());
    z.next_out = reinterpret_cast<Bytef*>(out.data());
    z.avail_out = static_cast<uInt>(out.size());
    const auto status = deflate(&z, Z_FINISH);
    out.resize(out.size() - z.avail_out);
    deflateEnd(&z);
    if (status != Z_STREAM_END || out.size() > template_nbt::max_template_file) return std::unexpected("cannot compress the template");
    return out;
}

std::optional<std::filesystem::path> template_path(const std::filesystem::path& world, std::string_view name) {
    if (contracts::editor::resource_name(name) != name || !contracts::editor::file_name(name) ||
        !contracts::editor::short_name(name) || name.size() > 512) return {};
    const auto colon = name.find(':');
    return world / "generated" / std::string(name.substr(0, colon)) / "structures" / (std::string(name.substr(colon + 1)) + ".nbt");
}

std::expected<contracts::editor::TemplateHandle, std::string> find_template_file(
    const contracts::VersionBundle& bundle, const std::filesystem::path& world, std::string_view name) {
    const auto path = template_path(world, name);
    std::error_code error;
    if (!path || !std::filesystem::is_regular_file(*path, error)) return nullptr;
    const auto size = std::filesystem::file_size(*path, error);
    if (error || size > template_nbt::max_template_file) return std::unexpected("the file is too large");
    std::ifstream in(*path, std::ios::binary);
    std::string bytes(static_cast<std::size_t>(size), '\0');
    if (!in.read(bytes.data(), static_cast<std::streamsize>(size))) return std::unexpected("the file cannot be read");
    auto read = read_template_file(bundle, bytes);
    if (!read) return std::unexpected(read.error());
    return std::make_shared<const Template>(std::move(*read));
}

void read_template_files(const contracts::VersionBundle& bundle, const std::filesystem::path& world,
                         contracts::editor::TemplateLibrary& library, std::vector<std::string>& notes) {
    namespace fs = std::filesystem;
    std::error_code error;
    const auto root = world / "generated";
    std::vector<std::string> names;
    for (fs::directory_iterator space(root, error), end; !error && space != end; space.increment(error)) {
        const auto base = space->path() / "structures";
        std::error_code inner;
        for (fs::recursive_directory_iterator file(base, inner), last; !inner && file != last; file.increment(inner))
            if (file->path().extension() == ".nbt" && file->is_regular_file(inner) && names.size() < library.max_templates)
                names.push_back(space->path().filename().string() + ':' + file->path().lexically_relative(base).replace_extension().generic_string());
    }
    std::ranges::sort(names);
    for (auto& name : names) {
        auto read = find_template_file(bundle, world, name);
        if (!read || !*read) notes.push_back("structure " + name + " was not read: " + (read ? "no such name" : read.error()));
        else if (!library.store(name, *read)) notes.push_back("structure " + name + " was not kept: too many structures");
    }
}

std::expected<void, std::string> store_template_file(const contracts::VersionBundle& bundle, const std::filesystem::path& world,
                                                     std::string_view name, const Template& value) {
    const auto bytes = write_template_file(bundle, value);
    if (!bytes) return std::unexpected(bytes.error());
    return store_template_bytes(world, name, *bytes);
}

std::expected<void, std::string> store_template_bytes(const std::filesystem::path& world, std::string_view name, std::string_view bytes) {
    const auto path = template_path(world, name);
    if (!path) return std::unexpected("not the name of a file");
    std::error_code error;
    std::filesystem::create_directories(path->parent_path(), error);
    const auto draft = path->parent_path() / ".structure.partial";
    std::ofstream out(draft, std::ios::binary | std::ios::trunc);
    if (error || !out.write(bytes.data(), static_cast<std::streamsize>(bytes.size())) || !out.flush())
        return std::unexpected("cannot write " + path->string());
    out.close();
    std::filesystem::rename(draft, *path, error);
    if (error) return std::unexpected("cannot write " + path->string());
    return {};
}

namespace {
class Host final : public gameplay::TemplateHost {
public:
    Host(const contracts::VersionBundle& bundle, const data::DataPacks* packs, std::optional<protocol::ComponentContext> components,
         std::shared_ptr<const gameplay::GameData> data)
        : bundle_(bundle), packs_(packs), components_(std::move(components)), data_(std::move(data)) {}

    contracts::editor::TemplateHandle find(std::string_view name) const override {
        if (!packs_ || contracts::editor::resource_name(name) != name) return nullptr;
        const std::scoped_lock lock(mutex_);
        const auto [it, fresh] = known_.try_emplace(std::string(name));
        if (fresh) {
            auto read = template_nbt::load(bundle_, *packs_, name, [&](std::string_view bytes) { return read_template_file(bundle_, bytes); });
            if (read) it->second = std::make_shared<const Template>(std::move(*read));
        }
        return it->second;
    }
    std::optional<gameplay::BlockEntity> contents(BlockState state, const contracts::Blob& blob) const override {
        auto tag = unpack(blob);
        if (!tag) return {};
        auto read = anvil::read_block_data(bundle_, components_, state, std::move(*tag), data_.get());
        if (!read) return {};
        return std::move(*read);
    }
    contracts::Blob save(BlockState state, const gameplay::BlockEntity& be) const override {
        const auto tag = anvil::write_block_data(bundle_, components_, state, be);
        return tag ? pack(protocol::nbt::canonical(*tag)) : contracts::Blob{};
    }
    std::optional<gameplay::Entity> actor(contracts::DimensionId level, const Template::Actor& a, const gameplay::TemplatePose& pose,
                                          contracts::Tick now) const override {
        using namespace gameplay::editor_cell;
        auto tag = unpack(a.data);
        if (!tag) return {};
        const auto at = turned(a.at, pose.mirror, pose.rotation);
        const auto cell = turned(a.cell, pose.mirror, pose.rotation);
        const auto id = text(*tag, "id");
        const bool frame = id == "minecraft:item_frame" || id == "minecraft:glow_item_frame", art = id == "minecraft:painting";
        contracts::Vec3 place{pose.origin.x + at.x, pose.origin.y + at.y, pose.origin.z + at.z};
        if (frame || art) {
            const BlockPos home{pose.origin.x + cell.x, pose.origin.y + cell.y, pose.origin.z + cell.z};
            if (bundle_.protocol == 769) {
                tag->set("TileX", Tag::int_(home.x));
                tag->set("TileY", Tag::int_(home.y));
                tag->set("TileZ", Tag::int_(home.z));
            } else tag->set("block_pos", Tag::int_array({home.x, home.y, home.z}));
            const std::string_view key = art ? "facing" : "Facing";
            // Seen in the recordings: what hangs turns first and is mirrored
            // after that, unlike its place.
            const auto turned_face = [&](int quarter) { // clockwise from south
                quarter = (quarter + static_cast<int>(pose.rotation)) % 4;
                if ((pose.mirror == Mirror::left_right && quarter % 2 == 0) || (pose.mirror == Mirror::front_back && quarter % 2)) quarter ^= 2;
                return quarter;
            };
            const auto face = static_cast<int>(whole(*tag, key));
            if (art) tag->set(std::string(key), Tag::byte(static_cast<std::int8_t>(turned_face(face & 3))));
            else if (face >= 2 && face < 6) {
                constexpr std::array<int, 6> quarter{0, 0, 2, 0, 1, 3};
                constexpr std::array<std::int8_t, 4> side{3, 4, 2, 5};
                tag->set(std::string(key), Tag::byte(side[static_cast<std::size_t>(turned_face(quarter[static_cast<std::size_t>(face)]))]));
            }
            place = {home.x + 0.5, home.y + 0.5, home.z + 0.5};
        }
        // A pack can supply just the non-default fields of a stand.
        if (id == "minecraft:armor_stand" && !tag->find("Motion")) {
            auto full = saved_entity("minecraft:armor_stand", *tag, bundle_.protocol);
            if (!full) return {};
            tag = std::move(full);
        }
        tag->set("Pos", doubles({place.x, place.y, place.z}));
        // The rules give it a new identity. A file need not hold one.
        tag->set("UUID", Tag::int_array({0, 0, 0, 1}));
        if (const auto* angles = tag->find("Rotation"); angles && angles->type() == TagType::list && angles->items().size() == 2) {
            auto list = Tag::list(TagType::float_);
            list.push(Tag::float_(turned_yaw(static_cast<float>(angles->items()[0].real()), pose.mirror, pose.rotation)));
            list.push(Tag::float_(static_cast<float>(angles->items()[1].real())));
            tag->set("Rotation", std::move(list));
        }
        auto read = anvil::read_entity(bundle_, components_, level, std::move(*tag), now, {}, true);
        if (!read) return {};
        read->id = {};
        read->uuid = {};
        if (frame || art) read->position = read->wall().object.center(art);
        return std::move(*read);
    }
    contracts::Blob save(contracts::DimensionId level, std::span<const gameplay::Entity* const> group) const override {
        const auto tag = anvil::write_entity(bundle_, components_, level, {group.begin(), group.end()});
        return tag ? pack(protocol::nbt::canonical(*tag)) : contracts::Blob{};
    }

private:
    const contracts::VersionBundle bundle_;
    const data::DataPacks* packs_;
    std::optional<protocol::ComponentContext> components_;
    std::shared_ptr<const gameplay::GameData> data_;
    // Files of the packs that were read; the answer never changes.
    mutable std::mutex mutex_;
    mutable std::unordered_map<std::string, contracts::editor::TemplateHandle> known_;
};
} // namespace

gameplay::TemplateHost::Handle template_host(const contracts::VersionBundle& bundle, const data::DataPacks* packs,
                                             std::optional<protocol::ComponentContext> components,
                                             std::shared_ptr<const gameplay::GameData> data) {
    return std::make_shared<const Host>(bundle, packs, std::move(components), std::move(data));
}
} // namespace circuit::server
