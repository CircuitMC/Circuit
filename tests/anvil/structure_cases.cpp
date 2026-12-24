// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../support/scenario.hpp"
#include "../support/structure_fixture.hpp"
#include <circuit/server/anvil.hpp>

namespace {
using namespace circuit::test;
namespace sample = circuit::test::structure_fixture;
namespace file = circuit::test::column_fixture;
namespace anvil = circuit::server::anvil;
constexpr circuit::entity::Uuid space{276, 171};

CIRCUIT_TEST("Anvil reproduces structure payloads for full and incomplete columns on both releases") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        WorldDump w;
        w.entity_namespace = space;
        w.next_entity_id = 1;
        w.level(sample::overworld).chunks.push_back({.pos = {}});
        file::Directory dir;
        const auto source = dir.root / "source";
        const anvil::ExportOptions out{.expected_entity_namespace = space};
        const anvil::ImportOptions in{.entity_namespace = space};
        anvil::export_world(w, bundle, source, out).value();
        const auto raw = sample::index({}, true, {{}, {-1, 0}});
        auto root = file::basic(bundle.data_version);
        root.set("structures", raw);
        file::write(source, root);
        auto live = anvil::import_world(source, bundle, in).value();
        const auto& data = live.state.overworld().chunks.front().structures;
        require(data.start("lab:bridge")->pieces.size() == 2 && data.references()[0].origins.size() == 2,
                "typed view retains multiple references");
        const auto target = dir.root / "target";
        anvil::export_world(live.state, bundle, target, out).value();
        require(*file::read(target).find("structures") == raw, "all piece fields survive");
        const auto proto = sample::unfinished(bundle, {});
        file::write(source, proto);
        auto retained = anvil::import_world(source, bundle, in).value();
        const auto frozen = dir.root / "incomplete";
        require(retained.state.overworld().chunks.empty() && retained.state.overworld().pending_structures.size() == 1,
                "retained source has no active terrain");
        anvil::export_world(retained.state, bundle, frozen, out).value();
        require(file::read(frozen) == proto, "the original non-full root is emitted with the same status");
        root.set("structures", sample::index({1, 0}, true));
        file::write(source, root);
        require(!anvil::import_world(source, bundle, in), "a start cannot impersonate another column");
    }
}
CIRCUIT_TEST("Anvil structure list is independent of generation and belongs to the Overworld flat source") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        WorldDump w;
        w.entity_namespace = space;
        w.next_entity_id = 1;
        w.level(sample::overworld).chunks.push_back({.pos = {}});
        const anvil::ImportOptions in{.entity_namespace = space, .read_flat_biome = true,
                                      .read_structure_settings = true};
        anvil::ExportOptions out{.expected_entity_namespace = space};
        const std::vector<std::string> selected{"minecraft:villages", "minecraft:pillager_outposts",
            "minecraft:mineshafts", "minecraft:ruined_portals", "minecraft:strongholds", "minecraft:trial_chambers"};
        for (bool enabled : {false, true}) {
            using circuit::gameplay::StructureSettings;
            for (auto selection : {StructureSettings{enabled}, StructureSettings{enabled, true},
                                   StructureSettings{enabled, false, selected},
                                   StructureSettings{enabled, false, {"minecraft:swamp_huts"}},
                                   StructureSettings{enabled, false, {"minecraft:swamp_huts"}, true}}) {
                file::Directory dir;
                const auto source = dir.root / "world";
                out.structures = selection;
                anvil::export_world(w, bundle, source, out).value();
                auto imported = anvil::import_world(source, bundle, in).value();
                require(imported.report.structures == selection && !imported.report.flat_layers.empty(),
                        "no overrides, the empty list and a selected set list are distinct");
            }
        }
        file::Directory dir;
        const auto reject = [&](std::string error) {
            const auto path = dir.root / "bad";
            require(!anvil::export_world(w, bundle, path, out), error);
        };
        out.structures = {true, true, selected};
        reject("a set list cannot also inherit defaults");
        out.structures = {true, false, selected, true};
        reject("multiple names cannot be encoded as a single holder");
        out.structures = {true, false, {"minecraft:huts", "minecraft:huts"}};
        reject("duplicate sets");
        out.structures = {true, false, {"Village"}};
        reject("a noncanonical ID");
        out.structures.flat_sets.clear();
        for (std::size_t i = 0; i <= circuit::gameplay::StructureSettings::max_sets; ++i)
            out.structures.flat_sets.push_back("lab:set" + std::to_string(i));
        reject("unbounded override lists");
    }
}
} // namespace
