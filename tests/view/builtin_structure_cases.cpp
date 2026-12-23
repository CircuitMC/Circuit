// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/density_pack.hpp"
#include "../support/scenario.hpp"
#include "../../src/data/structure_archive.hpp"
#include "../../src/server/structure_template.hpp"

namespace circuit::test {
namespace {
CIRCUIT_TEST("built-in fossil templates use exactly the selected archive and respect higher pack filters") {
    constexpr auto specimen = "minecraft:fossil/spine_1";
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto& other = **BundleRegistry::select_for_replay(
            bundle.protocol == 769 ? "java-1.21.8" : "java-1.21.4", portal_rules);
        const auto* jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto lookup = [](std::string_view, std::string_view) -> std::optional<bool> { return true; };
        auto loaded = data::DataPacks::load(bundle, {jar, {}}, lookup);
        require(loaded.has_value(), loaded ? "" : loaded.error());
        const auto packs = *loaded;
        loaded = std::unexpected("discarded original handle");
        require(!packs.resources("structure"), "built-in template data is outside the external resource and export maps");
        for (const auto* key : {specimen, "minecraft:fossil/spine_1_coal", "minecraft:nether_fossils/fossil_1"}) {
            const auto plan = server::load_template(bundle, packs, key);
            require(plan && plan->cell_count(), plan ? "empty fossil" : plan.error());
            require(!server::load_template(other, packs, key), "a different release cannot borrow this index");
        }
        for (const auto* key : {"lab:fossil/spine_1", "minecraft:../structure/fossil/spine_1",
                               "minecraft:/fossil/spine_1", "minecraft:fossil//spine_1",
                               "minecraft:fossil\\spine_1", "minecraft:fossil/spine_1.nbt"})
            require(!data::StructureArchive::read(packs, bundle, key), "invalid archive access");
        DensityPack top;
        top.files.clear();
        top.files["pack.mcmeta"] = R"({"pack":{"pack_format":61,"supported_formats":[61,81]},)"
            R"("filter":{"block":[{"namespace":"minecraft","path":"structure/fossil/spine_1\\.nbt"}]}})";
        top.files["data/minecraft/structure/fossil/spine_1_coal.nbt"] = "broken replacement";
        top.save();
        const auto overlay = data::DataPacks::load(bundle, {jar, {top.root}}, lookup);
        require(overlay.has_value(), overlay ? "" : overlay.error());
        require(!server::load_template(bundle, *overlay, specimen), "a filtered entry stays invisible");
        require(!server::load_template(bundle, *overlay, "minecraft:fossil/spine_1_coal"),
                "a malformed shadow cannot reveal a lower template");
        require(server::load_template(bundle, *overlay, "minecraft:fossil/spine_2").has_value(),
                "unrelated templates stay accessible in the same stack");
        require(server::load_template(bundle, packs, specimen).has_value(), "a different stack cannot edit this index");
    }
}
} // namespace
} // namespace circuit::test
