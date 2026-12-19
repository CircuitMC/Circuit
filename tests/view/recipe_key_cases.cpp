// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/recipe_book.hpp"
#include "../support/check.hpp"
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace {
using namespace circuit;
using test::require;

CIRCUIT_TEST("recipe keys without a display remain addressable and never consume display numbers") {
    namespace fs = std::filesystem;
    auto path = (fs::temp_directory_path() / "circuit-book-XXXXXX").string();
    require(::mkdtemp(path.data()) != nullptr, "temporary recipe pack");
    struct Pack {
        fs::path root;
        ~Pack() {
            std::error_code error;
            fs::remove_all(root, error);
        }
    } pack{path};
    const auto recipe = pack.root / "data/lab/recipe";
    fs::create_directories(recipe);
    std::ofstream(pack.root / "pack.mcmeta") << R"({"pack":{"pack_format":61,"supported_formats":[61,81]}})";
    std::ofstream(recipe / "a.json") << R"({"type":"minecraft:crafting_special_armordye"})";
    std::ofstream(recipe / "b.json") << R"({"type":"minecraft:crafting_special_mapextending"})";
    std::ofstream(recipe / "c.json") << R"({"type":"lab:unsupported"})";
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(version, contracts::player_rules);
        const auto packs = data::DataPacks::load(bundle, {{}, {pack.root}}, {}).value();
        const auto book = server::compile_recipe_book(packs, bundle, {});
        require(book.hidden.size() == 1 && book.hidden.contains("lab:a") &&
                book.by_id.size() == 1 && book.by_id.at("lab:b") == 0 && book.all == 2,
                "unshown, displayed but not awardable, and rejected are different cases");
        require(book.recipes.size() == 1 && !book.recipes.front().in_book, "no synthetic book entry");
        require(server::RecipeBook{}.hidden.empty(), "empty book compatibility");
    }
}
} // namespace
