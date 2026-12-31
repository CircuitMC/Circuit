// SPDX-License-Identifier: AGPL-3.0-only
// What the official servers saved, read and written again.
#include "saved_world.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/server/anvil.hpp>

namespace {
using namespace circuit::test;
using circuit::contracts::BundleRegistry;
using circuit::contracts::DimensionId;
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

// A level with nothing but the given field of an official one.
Tag bare_level(const VersionBundle& bundle, std::string_view key, const Tag& value) {
    auto data = Tag::compound(), root = Tag::compound();
    data.set("DataVersion", Tag::int_(bundle.data_version));
    data.set(std::string(key), value);
    root.set("Data", std::move(data));
    return root;
}

CIRCUIT_TEST("the End fight of each official release reads and is written in its own form") {
    for (const std::string release : {"1.21.4", "1.21.8"}) {
        const auto& bundle = bundle_of(release);
        const auto level = saved_world::load(saved_world::directory(release) / "level.dat");
        const auto* fight = level.find("Data")->find("DragonFight");
        const auto type = release == "1.21.4" ? TagType::int_array : TagType::list;
        require(fight->find("Gateways")->type() == type, "the recorded form");
        Directory dir;
        saved_world::save(dir.root / "world/level.dat", bare_level(bundle, "DragonFight", *fight));
        const auto read = anvil::import_world(dir.root / "world", bundle);
        require(read.has_value(), read ? "" : read.error());
        require(read->state.end_fight && read->state.end_fight->gateways.size() == 20 && read->state.end_fight->gateways[0] == 2 &&
                read->state.end_fight->gateways[1] == 17, "gateway order");
        const auto out = anvil::export_world(read->state, bundle, dir.root / "copy");
        require(out.has_value(), out ? "" : out.error());
        const auto copy = saved_world::load(dir.root / "copy/level.dat");
        const auto* gateways = copy.find("Data")->find("DragonFight")->find("Gateways");
        require(*gateways == *fight->find("Gateways"), "the same type and order");
    }
}

CIRCUIT_TEST("a filled map keeps the defaults each official release writes") {
    using circuit::protocol::nbt::canonical;
    for (const std::string release : {"1.21.4", "1.21.8"}) {
        const auto& bundle = bundle_of(release);
        const auto source = saved_world::directory(release);
        Directory dir;
        const auto world = dir.root / "world", copy = dir.root / "copy";
        saved_world::save(world / "level.dat", bare_level(bundle, "Time", Tag::long_(0)));
        for (const auto* file : {"data/idcounts.dat", "data/map_0.dat"})
            saved_world::put(world / file, saved_world::bytes(source / file));
        const auto read = anvil::import_world(world, bundle);
        require(read.has_value(), read ? "" : read.error());
        require(read->state.last_map_id == 0 && read->state.maps.size() == 1, "the first map");
        const auto& map = read->state.maps.front();
        require(!map.scale && !map.locked && map.tracking_position && !map.unlimited_tracking, "ordinary tracking");
        const auto out = anvil::export_world(read->state, bundle, copy);
        require(out.has_value(), out ? "" : out.error());
        for (const auto* file : {"data/idcounts.dat", "data/map_0.dat"})
            require(canonical(saved_world::load(copy / file)) == canonical(saved_world::load(source / file)), file);
    }
}

CIRCUIT_TEST("damaged map files are reported separately from the surviving map") {
    for (const std::string release : {"1.21.4", "1.21.8"}) {
        const auto& bundle = bundle_of(release);
        const auto source = saved_world::directory(release);
        Directory dir;
        const auto world = dir.root / "world";
        saved_world::save(world / "level.dat", bare_level(bundle, "Time", Tag::long_(0)));
        auto bytes = saved_world::bytes(source / "data/map_0.dat");
        saved_world::put(world / "data/map_0.dat", bytes);
        bytes.push_back(std::byte{});
        saved_world::put(world / "data/map_1.dat", bytes);
        const auto damage = [&](const char* file, const char* key, const char* target) {
            auto root = saved_world::load(source / "data" / file);
            auto data = *root.find("data");
            data.set(key, Tag::string("broken"));
            root.set("data", std::move(data));
            saved_world::save(world / "data" / target, root);
        };
        damage("map_0.dat", "colors", "map_2.dat");
        damage("map_0.dat", "scale", "map_3.dat");
        damage("map_0.dat", "trackingPosition", "map_4.dat");
        damage("idcounts.dat", "map", "idcounts.dat");
        require(!anvil::import_world(world, bundle), "strict import refuses damage");
        const auto read = anvil::import_world(world, bundle, {.unsupported = anvil::Unsupported::substitute}).value();
        require(read.state.maps.size() == 1 && read.state.maps.front().id == 0 && read.state.last_map_id == 0,
                "only the recorded map survives");
        require(read.report.unsupported.at("unreadable file") == 5, "count each broken file");
        for (const auto* name : {"idcounts.dat", "map_1.dat", "map_2.dat", "map_3.dat", "map_4.dat"})
            require(column_fixture::names(read.report, name, "unreadable file"), name);
    }
}

CIRCUIT_TEST("an End raid clock alone requires dimension conversion") {
    for (const std::string release : {"1.21.4", "1.21.8"}) {
        const auto& bundle = bundle_of(release);
        const auto file = fs::path("DIM1/data/raids_end.dat");
        Directory dir;
        const auto world = dir.root / "world", copy = dir.root / "copy";
        saved_world::save(world / "level.dat", bare_level(bundle, "Time", Tag::long_(0)));
        saved_world::put(world / file, saved_world::bytes(saved_world::directory(release) / file));
        anvil::ImportOptions options{.entity_namespace = realm};
        const auto refused = anvil::import_world(world, bundle, options);
        require(!refused && refused.error().contains("minecraft:the_end"), "no silent loss on import");
        options.unsupported = anvil::Unsupported::substitute;
        const auto omitted = anvil::import_world(world, bundle, options).value();
        require(omitted.state.raids.empty() && omitted.report.unsupported.at("dimension minecraft:the_end") == 1,
                "report the omitted dimension once");
        const auto read = anvil::import_world(world, bundle, {.entity_namespace = realm, .read_dimensions = true}).value();
        require(!read.state.raids.levels[1].empty(), "the End clock");
        const auto out = anvil::export_world(read.state, bundle, copy, {.expected_entity_namespace = realm});
        require(!out && out.error().contains("End raids") && !fs::exists(copy), "no silent loss on export");
    }
}

CIRCUIT_TEST("a level without raids reads as each official release saves it") {
    for (const std::string release : {"1.21.4", "1.21.8"}) {
        const auto& bundle = bundle_of(release);
        const auto file = fs::path("DIM1/data/raids_end.dat");
        const auto saved = saved_world::load(saved_world::directory(release) / file);
        require(!saved.find("data")->find("raids") && (saved.find("data")->find("Raids") != nullptr) == (release == "1.21.4"),
                "the recorded form");
        Directory dir;
        const auto level = saved_world::load(saved_world::directory(release) / "level.dat");
        saved_world::save(dir.root / "world/level.dat", bare_level(bundle, "Time", *level.find("Data")->find("Time")));
        saved_world::save(dir.root / "world" / file, saved);
        const anvil::ImportOptions in{.entity_namespace = realm, .read_dimensions = true};
        const auto read = anvil::import_world(dir.root / "world", bundle, in);
        require(read.has_value(), read ? "" : read.error());
        const auto& raids = read->state.raids.levels[1];
        require(raids.events.empty() && raids.clock > 0, "the clock of a level without raids");
        const auto out = anvil::export_world(read->state, bundle, dir.root / "copy",
                                             {.expected_entity_namespace = realm, .write_dimensions = true});
        require(out.has_value(), out ? "" : out.error());
        using circuit::protocol::nbt::canonical;
        require(canonical(saved_world::load(dir.root / "copy" / file)) == canonical(saved), "the same file");
    }
}
} // namespace
