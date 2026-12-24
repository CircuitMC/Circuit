// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../support/scenario.hpp"
#include <circuit/server/anvil.hpp>

namespace {
using namespace circuit::test;
namespace fixture = circuit::test::column_fixture;
namespace anvil = circuit::server::anvil;
using fixture::Tag;
using fixture::TagType;

CIRCUIT_TEST("Anvil classifies pending terrain updates and structural history before skipping unfinished neighbours") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        fixture::Directory dir;
        WorldDump state;
        state.next_entity_id = 1;
        state.level(DimensionId::overworld).chunks.push_back({.pos = {0, 0}});
        const auto path = dir.root / "data";
        require(anvil::export_world(state, bundle, path).has_value(), "export empty terrain");
        require(anvil::import_world(path, bundle).has_value(), "empty per-section lists and empty structure records");
        for (auto status : {"minecraft:full", "minecraft:noise"}) {
            const bool complete = std::string_view(status) == "minecraft:full";
            for (auto marker : {"PostProcessing", "starts", "References", "blending_data", "below_zero_retrogen"}) {
                auto input = fixture::basic(bundle.data_version);
                input.set("Status", Tag::string(status));
                const std::string_view name = marker;
                if (name == "PostProcessing") {
                    auto post = Tag::list(TagType::list);
                    for (int n = 0; n < 2; ++n) {
                        auto entries = Tag::list(TagType::short_);
                        entries.push(Tag::short_(2));
                        post.push(std::move(entries));
                    }
                    input.set(marker, std::move(post));
                } else if (name == "starts" || name == "References") {
                    auto entries = Tag::compound();
                    entries.set("minecraft:village", name == "starts" ? Tag::compound() : Tag::long_array({1}));
                    auto structures = Tag::compound();
                    structures.set(marker, std::move(entries));
                    input.set("structures", std::move(structures));
                } else input.set(marker, Tag::compound());
                fixture::write(path, input);
                const auto rejected = anvil::import_world(path, bundle);
                require(!rejected && rejected.error().contains(marker), marker);
                const auto relaxed = anvil::import_world(path, bundle, {.unsupported = anvil::Unsupported::substitute});
                require(relaxed && relaxed->report.chunks == static_cast<unsigned>(complete) &&
                        relaxed->report.unsupported.size() == 1 && relaxed->report.unsupported.begin()->first.contains(marker) &&
                        relaxed->report.unsupported.begin()->second == 1, "one explicit substitution per affected column field");
            }
        }
        for (auto marker : {"structures", "PostProcessing"}) {
            auto input = fixture::basic(bundle.data_version);
            input.set(marker, Tag::int_(0));
            fixture::write(path, input);
            const auto read = anvil::import_world(path, bundle, {.unsupported = anvil::Unsupported::substitute});
            require(read && read->report.chunks == 1 && fixture::names(read->report, "chunk 0 0", marker) &&
                    !anvil::import_world(path, bundle), "wrong NBT type is not an empty field");
        }
    }
}
} // namespace
