// SPDX-License-Identifier: AGPL-3.0-only
// What an import cannot keep is named, and costs nothing beside it.
#include "saved_world.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/server/anvil.hpp>
#include <cstdlib>
#include <format>
#include <map>
#include <optional>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
using namespace circuit::test;
using circuit::contracts::BundleRegistry;
using circuit::contracts::VersionBundle;
using saved_world::Tag;
using saved_world::TagType;
namespace fs = std::filesystem;
namespace server = circuit::server;
namespace anvil = server::anvil;
using Directory = column_fixture::Directory;
constexpr circuit::entity::Uuid realm{42, 9};

const VersionBundle& bundle_of(std::string_view release) {
    return **BundleRegistry::select_for_replay("java-" + std::string(release), circuit::contracts::portal_rules);
}

std::map<std::string, circuit::protocol::Bytes> contents(const fs::path& root) {
    std::map<std::string, circuit::protocol::Bytes> out;
    for (const auto& entry : fs::recursive_directory_iterator(root))
        if (entry.is_regular_file()) out.emplace(entry.path().lexically_relative(root).generic_string(), saved_world::bytes(entry.path()));
    return out;
}

// The options of `--import-anvil --substitute`.
anvil::ImportOptions options(const server::ServerData* data = nullptr) {
    anvil::ImportOptions in;
    in.unsupported = anvil::Unsupported::substitute;
    in.read_flat_biome = in.read_empty_flat = in.read_void_platform = true;
    in.read_tick_targets = in.read_passive_spawners = in.read_mob_spawners = true;
    in.read_dimensions = in.read_structure_settings = true;
    in.entity_namespace = realm;
    if (data) {
        in.players = anvil::PlayerFiles{data->recipe_book.get(), data->game.get()};
        in.components = data->components;
    }
    return in;
}

CIRCUIT_TEST("a world of the official servers imports with a named list of losses") {
    for (const auto& [world, release] : {std::pair{"1.21.4", "1.21.4"}, {"1.21.8", "1.21.8"}, {"1.21.4-opened-by-1.21.8", "1.21.8"}}) {
        const auto* jar = official_jar(std::string_view(release) == "1.21.4" ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto& bundle = bundle_of(release);
        const auto data = server::load_server_data(bundle, {jar, {}});
        require(data.has_value(), data ? "" : data.error());
        const auto source = saved_world::directory(world);
        const auto before = contents(source);
        const auto read = anvil::import_world(source, bundle, options(&*data));
        require(read.has_value(), read ? "" : std::format("{}: {}", world, read.error()));
        require(contents(source) == before, "the source is as it was");
        std::map<std::string, std::size_t> counted;
        std::string lines;
        for (const auto& loss : read->report.losses) {
            counted[loss.kind] += loss.count;
            lines += anvil::loss_text(loss) + '\n';
        }
        require(counted == read->report.unsupported, "every counted loss has a place");
        const auto golden = saved_world::directory(std::string(world) + ".losses.txt");
        if (const char* out = std::getenv("CIRCUIT_LOSSES_OUT"); out && *out) {
            saved_world::put(fs::path(out) / golden.filename(), std::as_bytes(std::span{lines}));
            continue;
        }
        const auto expected = saved_world::bytes(golden);
        const std::string_view wanted{reinterpret_cast<const char*>(expected.data()), expected.size()};
        std::size_t at = 0;
        while (at < lines.size() && at < wanted.size() && lines[at] == wanted[at]) ++at;
        const auto start = lines.rfind('\n', at ? at - 1 : 0) + 1;
        require(lines == wanted, std::format("{}: first difference: {}", world, lines.substr(start, 300)));
    }
}

// ---- damage

Tag object(std::initializer_list<std::pair<const char*, Tag>> fields) {
    auto out = Tag::compound();
    for (const auto& [key, value] : fields) out.set(key, value);
    return out;
}
Tag list(TagType type, std::initializer_list<Tag> values) {
    auto out = Tag::list(type);
    for (const auto& value : values) out.push(value);
    return out;
}
Tag s(std::string text) { return Tag::string(std::move(text)); }

struct World {
    Directory dir;
    const VersionBundle& bundle;
    fs::path root{dir.root / "world"};
    explicit World(std::string_view release = "1.21.8") : bundle(bundle_of(release)) {
        fs::create_directories(root / "region");
        fs::create_directories(dir.root / "spare/region");
        level({});
    }
    void level(std::initializer_list<std::pair<const char*, Tag>> fields) const {
        auto data = object({{"DataVersion", Tag::int_(bundle.data_version)}, {"Time", Tag::long_(1000)}});
        for (const auto& [key, value] : fields) data.set(key, value);
        saved_world::save(root / "level.dat", object({{"Data", data}}));
    }
    Tag column() const { return column_fixture::basic(bundle.data_version); }
    void entities(std::initializer_list<Tag> records) const {
        // The region writer below takes any root with a position.
        auto root_tag = object({{"DataVersion", Tag::int_(bundle.data_version)}, {"Position", Tag::int_array({0, 0})},
                                {"Entities", list(TagType::compound, records)}});
        const auto spare = dir.root / "spare";
        column_fixture::write(spare, root_tag);
        fs::create_directories(root / "entities");
        fs::copy_file(spare / "region/r.0.0.mca", root / "entities/r.0.0.mca", fs::copy_options::overwrite_existing);
    }
    anvil::ImportResult read() const {
        auto result = anvil::import_world(root, bundle, options());
        require(result.has_value(), result ? "" : result.error());
        return std::move(*result);
    }
};

std::string all(const anvil::ImportReport& report) {
    std::string out;
    for (const auto& loss : report.losses) out += anvil::loss_text(loss) + '\n';
    return out;
}
void named(const anvil::ImportReport& report, std::string_view text) {
    require(all(report).contains(text), std::format("expected \"{}\" in:\n{}", text, all(report)));
}

CIRCUIT_TEST("a cut off chunk record is named and the others are read") {
    World w;
    const auto file = w.root / "region/r.0.0.mca";
    column_fixture::write(w.root, w.column());
    auto region = saved_world::bytes(file);
    // A second column whose place is far outside the file.
    region[4 * 5 + 1] = std::byte{0x7f};
    region[4 * 5 + 3] = std::byte{1};
    saved_world::put(file, region);
    const auto read = w.read();
    require(read.report.chunks == 1, "the good column");
    named(read.report, "minecraft:overworld chunk 5 0: damaged chunk (its place is outside the file)");

    // The stream itself.
    region = saved_world::bytes(file);
    for (std::size_t i = 8192 + 40; i < 8192 + 60; ++i) region[i] = std::byte{0xff};
    saved_world::put(file, region);
    const auto broken = w.read();
    require(broken.report.chunks == 0, "a damaged stream");
    named(broken.report, "minecraft:overworld chunk 0 0: damaged chunk");

    region.resize(3000);
    saved_world::put(file, region);
    require(w.read().report.chunks == 0, "a file cut in its header");
}

CIRCUIT_TEST("a damaged level.dat falls back to the save before") {
    World w;
    w.level({{"LevelName", s("Before")}});
    fs::copy_file(w.root / "level.dat", w.root / "level.dat_old");
    saved_world::put(w.root / "level.dat", std::vector<std::byte>(100));
    const auto read = w.read();
    require(read.report.level_name == "Before", "the older file");
    named(read.report, "level.dat: newest level.dat (");
    saved_world::put(w.root / "level.dat_old", std::vector<std::byte>(100));
    require(!anvil::import_world(w.root, w.bundle, options()), "neither file");
}

CIRCUIT_TEST("a world that a running game holds is refused") {
    World w;
    const auto lock = w.root / "session.lock";
    saved_world::put(lock, std::vector<std::byte>(3));
    require(anvil::import_world(w.root, w.bundle, options()).has_value(), "a lock file that nobody holds");
    int ready[2], done[2];
    require(::pipe(ready) == 0 && ::pipe(done) == 0, "make pipes");
    const auto child = ::fork();
    require(child >= 0, "start the holder");
    if (child == 0) {
        ::close(done[1]);
        const int fd = ::open(lock.c_str(), O_RDWR);
        struct flock all{};
        all.l_type = F_WRLCK;
        all.l_whence = SEEK_SET;
        char c = ::fcntl(fd, F_SETLK, &all) == 0 ? 'y' : 'n';
        static_cast<void>(!::write(ready[1], &c, 1));
        static_cast<void>(!::read(done[0], &c, 1));
        ::_exit(0);
    }
    ::close(ready[1]);
    ::close(done[0]);
    char held{};
    const bool heard = ::read(ready[0], &held, 1) == 1;
    const auto refused = anvil::import_world(w.root, w.bundle, options());
    ::close(done[1]);
    ::close(ready[0]);
    ::waitpid(child, nullptr, 0);
    require(heard && held == 'y', "the holder took the lock");
    require(!refused && refused.error().contains("open in another program"), "a held world");
}

CIRCUIT_TEST("a saved file that cannot be read costs itself only") {
    World w;
    column_fixture::write(w.root, w.column());
    for (const auto* name : {"scoreboard", "random_sequences", "raids", "idcounts", "map_3", "chunks", "command_storage_demo"})
        saved_world::put(w.root / "data" / (std::string(name) + ".dat"), std::vector<std::byte>(20));
    saved_world::save(w.root / "data/map_4.dat", object({{"DataVersion", Tag::int_(w.bundle.data_version)},
        {"data", object({{"dimension", s("minecraft:overworld")}, {"xCenter", Tag::int_(64)}, {"zCenter", Tag::int_(64)}})}}));
    const auto read = w.read();
    require(read.report.chunks == 1 && read.state.maps.size() == 1 && read.state.maps[0].id == 4, "the readable rest");
    for (const auto* name : {"scoreboard", "random_sequences", "raids", "idcounts", "map_3", "chunks", "command_storage_demo"})
        named(read.report, std::format("data/{}.dat: ", name));
}

CIRCUIT_TEST("settings without a counterpart are named") {
    World w;
    w.level({{"hardcore", Tag::boolean(true)}, {"DifficultyLocked", Tag::boolean(true)}, {"BorderSize", Tag::double_(500)},
             {"GameRules", object({{"randomTickSpeed", s("many")}, {"keepInventory", s("true")}})},
             {"DataPacks", object({{"Enabled", list(TagType::string, {s("vanilla"), s("file/arena")})},
                                   {"Disabled", Tag::list(TagType::end)}})}});
    const auto read = w.read();
    for (const auto* text : {"level.dat: hardcore mode", "level.dat: locked difficulty", "level.dat: world border (BorderSize 500)",
                             "level.dat: game rule randomTickSpeed ("})
        named(read.report, text);
    require(std::ranges::any_of(read.report.notes, [](const auto& note) { return note.contains("data pack file/arena"); }),
            "a remark on the selected pack");
    require(read.state.game_rules.contains("keepInventory"), "the valid rule");
    auto strict = options();
    strict.unsupported = anvil::Unsupported::reject;
    const auto refused = anvil::import_world(w.root, w.bundle, strict);
    require(!refused && refused.error().contains("level.dat: hardcore mode"), "the default refuses and names the place");
}

CIRCUIT_TEST("an unknown property, biome or section leaves the rest of the column") {
    World w;
    auto column = w.column();
    const auto section = [](int y, Tag states, const char* biome) {
        return object({{"Y", Tag::byte(static_cast<std::int8_t>(y))}, {"block_states", std::move(states)},
                       {"biomes", object({{"palette", list(TagType::string, {s(biome)})}})}});
    };
    const auto palette = [](Tag state) { return object({{"palette", list(TagType::compound, {std::move(state)})}}); };
    column.set("sections", list(TagType::compound, {
        section(0, palette(object({{"Name", s("minecraft:oak_log")}, {"Properties", object({{"axis", s("x")}, {"glow", s("1")}})}})), "minecraft:plains"),
        section(1, palette(object({{"Name", s("minecraft:stone")}})), "demo:moon"),
        section(2, object({{"palette", s("nothing")}}), "minecraft:plains"),
        section(3, palette(object({{"Name", s("demo:ruby")}})), "minecraft:plains")}));
    column_fixture::write(w.root, column);
    const auto read = w.read();
    require(read.report.chunks == 1, "the column");
    named(read.report, "minecraft:overworld block 0 0 0: block minecraft:oak_log x4096 (the first in its section; read as minecraft:oak_log[axis=x])");
    named(read.report, "block demo:ruby x4096");
    named(read.report, "minecraft:overworld chunk 0 0: biomes of a chunk (");
}

CIRCUIT_TEST("a chunk in the place of another is read there") {
    World w;
    auto column = w.column();
    column.set("xPos", Tag::int_(7));
    column_fixture::write(w.root, column);
    const auto read = w.read();
    require(read.report.chunks == 1, "the column");
    named(read.report, "minecraft:overworld chunk 0 0: chunk stored in the place of another (saved as chunk 7 0)");
}

Tag at(double x, double y, double z) {
    return list(TagType::double_, {Tag::double_(x), Tag::double_(y), Tag::double_(z)});
}
Tag dropped(std::optional<Tag> uuid, double x) {
    auto out = object({{"id", s("minecraft:item")}, {"Pos", at(x, 70, 1)}, {"Motion", at(0, 0, 0)},
                       {"Item", object({{"id", s("minecraft:stone")}, {"count", Tag::int_(1)}})}, {"Age", Tag::short_(0)},
                       {"PickupDelay", Tag::short_(0)}, {"Health", Tag::short_(5)}});
    if (uuid) out.set("UUID", *uuid);
    return out;
}

CIRCUIT_TEST("entities without a usable identity get one") {
    World w;
    column_fixture::write(w.root, w.column());
    const auto id = Tag::int_array({1, 2, 3, 4});
    w.entities({dropped(id, 1), dropped(id, 2), dropped({}, 3), dropped(Tag::int_array({0, 0, 0, 0}), 4)});
    const auto read = w.read();
    require(read.report.entities == 4, all(read.report));
    named(read.report, "minecraft:overworld at 2.0 70.0 1.0, minecraft:item: entity identity (");
    named(read.report, "at 3.0 70.0 1.0");
    named(read.report, "at 4.0 70.0 1.0");
    const auto again = w.read();
    for (std::size_t i = 0; i < 4; ++i)
        require(read.state.level({}).entities[i].uuid == again.state.level({}).entities[i].uuid, "the same identity in each import");
}

CIRCUIT_TEST("passengers without a seat stand beside their carrier") {
    World w;
    column_fixture::write(w.root, w.column());
    auto carrier = dropped(Tag::int_array({1, 2, 3, 4}), 5);
    carrier.set("Passengers", list(TagType::compound, {dropped(Tag::int_array({1, 2, 3, 5}), 5)}));
    auto lost = object({{"id", s("minecraft:nothing")}, {"UUID", Tag::int_array({1, 2, 3, 6})}, {"Pos", at(8, 70, 8)},
                        {"CustomName", s("Rex")}, {"Owner", Tag::int_array({1, 2, 3, 7})}});
    lost.set("Passengers", list(TagType::compound, {dropped(Tag::int_array({1, 2, 3, 8}), 8)}));
    w.entities({carrier, lost});
    const auto read = w.read();
    require(read.report.entities == 3, all(read.report));
    named(read.report, "minecraft:overworld at 5.0 70.0 1.0, minecraft:item: entity passengers (set down beside minecraft:item)");
    named(read.report, "minecraft:overworld at 8.0 70.0 8.0, minecraft:nothing \"Rex\", owner 00000001-0000-0002-0000-000300000007: "
                       "entity minecraft:nothing");
}

CIRCUIT_TEST("an item keeps all but its unknown component") {
    World w;
    column_fixture::write(w.root, w.column());
    auto stack = dropped(Tag::int_array({1, 2, 3, 4}), 5);
    stack.set("Item", object({{"id", s("minecraft:stone")}, {"count", Tag::int_(500)},
                              {"components", object({{"demo:glow", Tag::int_(1)}, {"minecraft:repair_cost", Tag::int_(3)}})}}));
    w.entities({stack});
    const auto read = w.read();
    require(read.report.entities == 1, all(read.report));
    const auto& item = read.state.level({}).entities[0].item().stack;
    require(item.count == 1 && !item.components.empty(), "one stone with its repair cost");
    named(read.report, "item component demo:glow");
    named(read.report, "item count 500");
}
} // namespace
