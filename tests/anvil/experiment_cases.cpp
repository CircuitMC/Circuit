// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/gameplay/game_data.hpp>
#include "../../src/server/anvil_experiment.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/protocol/framing.hpp>
#include <circuit/protocol/nbt.hpp>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <span>

namespace {
using namespace circuit;
using test::require;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
namespace fs = std::filesystem;
namespace anvil = server::anvil;

struct TemporaryWorld {
    fs::path path;
    TemporaryWorld() {
        auto name = (fs::temp_directory_path() / "circuit-experiment-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "temporary directory");
        path = name;
    }
    ~TemporaryWorld() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

Tag names(std::initializer_list<std::string_view> entries) {
    auto list = Tag::list(TagType::string);
    for (const auto entry : entries) list.push(Tag::string(std::string(entry)));
    return list;
}

Tag packs(Tag enabled, Tag disabled) {
    auto group = Tag::compound();
    group.set("Enabled", std::move(enabled));
    group.set("Disabled", std::move(disabled));
    return group;
}

void write_level(const fs::path& path, const contracts::VersionBundle& bundle, Tag data, bool duplicate = false) {
    data.set("DataVersion", Tag::int_(bundle.data_version));
    if (duplicate) data.set("enabled_Features", names({"minecraft:vanilla"}));
    auto root = Tag::compound();
    root.set("Data", std::move(data));
    protocol::Writer w;
    protocol::nbt::write_named(w, "", root);
    auto bytes = w.take();
    if (duplicate) {
        constexpr std::string_view alias = "enabled_Features";
        auto found = std::ranges::search(bytes, std::as_bytes(std::span(alias)));
        require(!found.empty(), "duplicate key fixture");
        found[8] = std::byte{0x66};
    }
    const auto compressed = protocol::deflate_bytes(bytes);
    std::ofstream(path / "level.dat", std::ios::binary)
        .write(reinterpret_cast<const char*>(compressed.data()), static_cast<std::streamsize>(compressed.size()));
}

Tag minecart() {
    auto level = Tag::compound();
    level.set("DataPacks", packs(names({"vanilla", "minecart_improvements"}), names({"redstone_experiments", "trade_rebalance"})));
    level.set("enabled_features", names({"minecraft:vanilla", "minecraft:minecart_improvements"}));
    return level;
}

CIRCUIT_TEST("ordinary Anvil conversion preserves legacy packs and refuses experimental sources") {
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& version = **contracts::BundleRegistry::select_for_simulation(release);
        TemporaryWorld tmp;
        auto ordinary = Tag::compound();
        write_level(tmp.path, version, ordinary);
        auto read = anvil::import_world(tmp.path, version);
        require(read && !read->report.experiment, "legacy level without a pack list");
        ordinary.set("DataPacks", packs(names({"vanilla", "file/trade_rebalance"}), names({"trade_rebalance"})));
        ordinary.set("enabled_features", names({"minecraft:vanilla"}));
        write_level(tmp.path, version, ordinary);
        read = anvil::import_world(tmp.path, version);
        require(read && !read->report.experiment, "an external name or a disabled pack does not activate experiments");
        const auto target = tmp.path / "ordinary";
        auto written = anvil::export_world(read->state, version, target);
        require(written && !written->experiment && anvil::import_world(target, version), "ordinary round trip");
        for (auto policy : {anvil::Unsupported::reject, anvil::Unsupported::substitute}) {
            const auto refuse = [&](Tag data, bool duplicate = false) {
                write_level(tmp.path, version, std::move(data), duplicate);
                require(!anvil::import_world(tmp.path, version, {.unsupported = policy}), "refuse an experimental or ambiguous source");
            };
            refuse(minecart());
            auto active = Tag::compound();
            active.set("DataPacks", packs(names({"vanilla", "trade_rebalance"}), names({})));
            refuse(active);
            active.set("DataPacks", packs(names({"vanilla", "minecraft:trade_rebalance"}), names({})));
            refuse(active);
            auto conflict = Tag::compound();
            conflict.set("enabled_features", names({"minecraft:vanilla", "minecraft:redstone_experiments"}));
            refuse(conflict);
            refuse(conflict, true);
            conflict.set("enabled_features", names({"minecraft:other"}));
            refuse(conflict);
            conflict.set("enabled_features", Tag::int_(1));
            refuse(conflict);
        }
    }
}

CIRCUIT_TEST("experimental Anvil conversion binds all three profiles to the verified release") {
    for (bool newer : {false, true}) {
        const auto* jar = test::official_jar(newer ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        const auto& version = **contracts::BundleRegistry::select_for_simulation(newer ? "java-1.21.8" : "java-1.21.4");
        const auto& other = **contracts::BundleRegistry::select_for_simulation(newer ? "java-1.21.4" : "java-1.21.8");
        for (auto name : {"minecart_improvements", "redstone_experiments", "trade_rebalance"}) {
            TemporaryWorld tmp;
            auto data = server::load_experimental_server_data(version, {jar, {}}, name);
            require(data.has_value(), data ? "" : data.error());
            if (std::string_view(name) == "trade_rebalance") {
                const auto& trades = data->game->trades;
                require(!trades.books.empty() && !trades.equipment.empty() && trades.armor.size() == 36,
                        "the trade tags and armor providers resolve against this registry");
                constexpr int master[]{3, 3, 2, 3, 1, 1, 2};
                for (std::size_t i = 0; i < std::size(master); ++i)
                    require(trades.common[i].size() == 3 && trades.special[i].size() == 1 &&
                            trades.special[i][0].level == master[i], "all seven librarian pools have their own master tier");
            }
            const auto path = tmp.path / "world";
            anvil::ExportOptions options;
            options.flat_layers = {{"minecraft:stone", 4}};
            options.flat_biome = "minecraft:desert";
            const auto target = anvil::export_experimental_world({}, version, path, *data, options);
            require(target && target->experiment && target->experiment->name == name &&
                    target->experiment->fingerprint == data->fingerprint(), "verified export identity");
            require(!anvil::import_world(path, version), "ordinary import cannot drop a selected profile");
            const auto read = anvil::import_experimental_world(path, version, *data, {.read_flat_biome = true});
            require(read && read->report.experiment && read->report.experiment->name == name &&
                    read->report.experiment->fingerprint == data->fingerprint() && read->report.flat_biome == options.flat_biome &&
                    read->report.flat_layers == options.flat_layers, "profile and generator are independent");
            const auto invalid = tmp.path / "invalid";
            require(!anvil::export_experimental_world({}, other, invalid, *data), "cross-release export refused");
            require(!anvil::import_experimental_world(path, other, *data), "cross-release import refused");
            require(!anvil::export_experimental_world({}, version, invalid, {}), "unprepared export refused");
            require(!anvil::import_experimental_world(path, version, {}), "unprepared import refused");
            for (const auto key : {"minecartMaxSpeed", "unrecognized"}) {
                gameplay::WorldDump modified;
                modified.game_rules[key] = std::string_view(name) == "minecart_improvements" ? 1001 : 9;
                const auto result = anvil::export_experimental_world(modified, version, invalid, *data);
                require(!result && result.error().contains(key), "unsupported rule cannot be silently lost on export");
            }
            if (std::string_view(name) == "minecart_improvements") {
                for (auto speed : {1, 8, 9, 1000}) {
                    gameplay::WorldDump modified;
                    gameplay::set_game_rule(version, modified.game_rules, {"minecartMaxSpeed", speed});
                    const auto copy = tmp.path / std::to_string(speed);
                    require(anvil::export_experimental_world(modified, version, copy, *data).has_value(), "save speed");
                    const auto result = anvil::import_experimental_world(copy, version, *data);
                    require(result && result->state.game_rules == modified.game_rules, "restore non-default speed");
                }
            }
            auto incomplete = version;
            incomplete.schema.game_rules = {};
            require(!anvil::export_experimental_world({}, incomplete, invalid, *data) &&
                    !anvil::import_experimental_world(path, incomplete, *data), "wrong rule schema refused both ways");
            options.components = data->components;
            require(!anvil::export_experimental_world({}, version, invalid, *data, options), "two sources for export components");
            require(!anvil::import_experimental_world(path, version, *data, {.components = data->components}),
                    "two sources for import components");
            data->packs.reset();
            require(!anvil::export_experimental_world({}, version, invalid, *data) &&
                    !anvil::import_experimental_world(path, version, *data), "stale verified data refused both ways");
            require(!fs::exists(invalid) && !fs::exists(invalid.string() + ".partial"), "no partial world on rejection");
        }
    }
}

CIRCUIT_TEST("experimental Anvil import checks the enabled stack and both feature sets before substitution") {
    for (bool newer : {false, true}) {
        const auto* jar = test::official_jar(newer ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        const auto& bundle = **contracts::BundleRegistry::select_for_simulation(newer ? "java-1.21.8" : "java-1.21.4");
        auto data = server::load_experimental_server_data(bundle, {jar, {}}, "minecart_improvements");
        require(data.has_value(), data ? "" : data.error());
        TemporaryWorld tmp;
        for (auto policy : {anvil::Unsupported::reject, anvil::Unsupported::substitute}) {
            const auto check = [&](Tag level, bool valid, bool duplicate = false) {
                write_level(tmp.path, bundle, std::move(level), duplicate);
                const auto read = anvil::import_experimental_world(tmp.path, bundle, *data, {.unsupported = policy});
                require(read.has_value() == valid, read ? "unexpectedly accepted" : read.error());
            };
            check(minecart(), true);
            auto reversed = minecart();
            reversed.set("enabled_features", names({"minecraft:minecart_improvements", "minecraft:vanilla"}));
            reversed.set("DataPacks", packs(names({"vanilla", "minecart_improvements"}),
                                            names({"trade_rebalance", "redstone_experiments"})));
            check(std::move(reversed), true);
            check(Tag::compound(), false);
            check(minecart(), false, true);
            auto wrong = minecart();
            auto version = Tag::compound();
            version.set("Id", Tag::int_(bundle.data_version));
            version.set("Name", Tag::string("unknown"));
            wrong.set("Version", std::move(version));
            check(std::move(wrong), false);
            auto empty_rules = minecart();
            empty_rules.set("GameRules", Tag::compound());
            check(std::move(empty_rules), true);
            for (auto flags : {names({}), names({"minecraft:vanilla"}), names({"minecraft:vanilla", "minecraft:unknown"}),
                               names({"minecraft:vanilla", "minecraft:minecart_improvements", "minecraft:trade_rebalance"}),
                               names({"minecraft:minecart_improvements", "minecraft:minecart_improvements"}), Tag::int_(1)}) {
                auto level = minecart();
                level.set("enabled_features", std::move(flags));
                check(std::move(level), false);
            }
            for (auto list : {names({}), names({"vanilla"}), names({"vanilla", "unknown"}), names({"vanilla", "trade_rebalance"}),
                              names({"minecart_improvements", "vanilla"}), names({"vanilla", "minecart_improvements", "file/other"}),
                              names({"vanilla", "minecart_improvements", "minecart_improvements"}), Tag::string("vanilla")}) {
                auto level = minecart();
                level.set("DataPacks", packs(std::move(list), names({"redstone_experiments", "trade_rebalance"})));
                check(std::move(level), false);
            }
            for (auto list : {names({}), names({"minecart_improvements", "trade_rebalance"}),
                              names({"redstone_experiments", "redstone_experiments"}), Tag::int_(0)}) {
                auto level = minecart();
                level.set("DataPacks", packs(names({"vanilla", "minecart_improvements"}), std::move(list)));
                check(std::move(level), false);
            }
            const auto* speed = bundle.schema.game_rule("minecartMaxSpeed");
            require(speed && speed->experimental, "minecart rule available");
            const auto normal = std::to_string(speed->default_value);
            for (auto value : {Tag::string(normal), Tag::string(std::to_string(speed->default_value + 1)),
                               Tag::string("1"), Tag::string("1000"), Tag::string("1001"), Tag::string("0"),
                               Tag::string("-1"), Tag::string("8x"), Tag::string("invalid"), Tag::int_(speed->default_value)}) {
                auto level = minecart();
                auto rules = Tag::compound();
                rules.set("minecartMaxSpeed", value);
                level.set("GameRules", std::move(rules));
                check(std::move(level), value == Tag::string(normal) || value == Tag::string("1") ||
                      value == Tag::string("1000") || value == Tag::string(std::to_string(speed->default_value + 1)));
            }
        }
    }
}
} // namespace
