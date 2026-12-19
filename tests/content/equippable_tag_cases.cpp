// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <filesystem>
#include <fstream>

namespace {
using namespace circuit;
using test::require;

CIRCUIT_TEST("equippable player filters use only resolved entity type tags from the active pack stack") {
    auto path = (std::filesystem::temp_directory_path() / "circuit-gear-XXXXXX").string();
    require(::mkdtemp(path.data()) != nullptr, "create fixture directory");
    const std::filesystem::path root{path};
    const auto write = [&](std::filesystem::path rel, std::string_view contents) {
        std::filesystem::create_directories((root / rel).parent_path());
        std::ofstream(root / rel) << contents;
    };
    for (auto pack : {"base", "override"})
        write(std::filesystem::path(pack) / "pack.mcmeta", R"({"pack":{"pack_format":61,"supported_formats":[61,81]}})");
    write("base/data/demo/tags/entity_type/eligible.json", R"({"values":["pig","minecraft:player"]})");
    write("base/data/demo/tags/entity_type/nested.json", R"({"values":["#demo:eligible","wolf"]})");
    write("base/data/demo/tags/entity_type/empty.json", R"({"values":[]})");
    write("base/data/demo/tags/entity_type/changed.json", R"({"values":["pig"]})");
    write("base/data/demo/tags/item/changed.json", R"({"values":["stone"]})");
    write("override/data/demo/tags/entity_type/eligible.json", R"({"replace":true,"values":["pig"]})");
    write("override/data/demo/tags/entity_type/changed.json", R"({"values":["player"]})");
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        const auto original = server::load_server_data(bundle, {{}, {root / "base"}});
        const auto updated = server::load_server_data(bundle, {{}, {root / "base", root / "override"}});
        require(original && original->game && updated && updated->game && original->fingerprint() != updated->fingerprint(),
                "distinct pack stacks");
        const auto& first = original->game->player_type_tags;
        const auto& second = updated->game->player_type_tags;
        require(first.contains("demo:eligible") && first.contains(std::string_view("demo:nested")) &&
                !first.contains("demo:changed") && !first.contains("demo:empty") && !first.contains("demo:missing") &&
                !first.contains("#demo:eligible"), "fully qualified tags only");
        require(!second.contains("demo:eligible") && !second.contains("demo:nested") && second.contains("demo:changed") &&
                !second.contains("demo:empty") && !second.contains("demo:missing"), "replace, nested resolution and append");
    }
    std::filesystem::remove_all(root);
}
} // namespace
