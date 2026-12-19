// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../support/scenario.hpp"
#include <circuit/server/anvil.hpp>
#include <limits>

namespace {
using namespace circuit::test;
namespace fixture = circuit::test::column_fixture;
namespace anvil = circuit::server::anvil;
using fixture::Tag;
using fixture::TagType;
constexpr circuit::entity::Uuid space{57, 113};
constexpr auto main_level = DimensionId::overworld;

WorldDump world() {
    WorldDump state;
    state.entity_namespace = space;
    state.next_entity_id = 1;
    state.time = 1922;
    state.level(main_level).chunks.push_back({.pos = {0, 0}});
    return state;
}

CIRCUIT_TEST("Anvil preserves the inhabited counter independently of LastUpdate and the pending tick clock") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        fixture::Directory dir;
        auto state = world();
        const auto source = dir.root / "source";
        const anvil::ImportOptions input{.entity_namespace = space};
        require(anvil::export_world(state, bundle, source, {.expected_entity_namespace = space}).has_value(), "initial export");
        auto record = fixture::basic(bundle.data_version);
        fixture::write(source, record);
        const auto legacy = anvil::import_world(source, bundle, input);
        require(legacy && !legacy->state.overworld().chunks.at(0).inhabited_time, "an absent counter defaults to zero");
        // Long fields from complete columns in the two official worlds.
        const auto previous = bundle.protocol == 769 ? 203 : 202;
        const auto age = bundle.protocol == 769 ? 130 : 182;
        record.set("LastUpdate", Tag::long_(previous));
        record.set("InhabitedTime", Tag::long_(age));
        fixture::write(source, record);
        auto saved = anvil::import_world(source, bundle, input);
        require(saved.has_value(), saved ? "imported column" : saved.error());
        const auto& chunk = saved->state.overworld().chunks.at(0);
        require(chunk.inhabited_time == age && chunk.saved_at == state.time, "unloaded clocks start at import time");
        const auto target = dir.root / "target";
        require(anvil::export_world(saved->state, bundle, target, {.expected_entity_namespace = space}).has_value(), "re-export");
        const auto written = fixture::read(target);
        require(*written.find("InhabitedTime") == Tag::long_(age) && *written.find("LastUpdate") == Tag::long_(state.time),
                "existing counter and current save time as Long tags");
        for (auto value : {Tag::long_(-1), Tag::int_(age), Tag::string("0")}) {
            record.set("InhabitedTime", value);
            fixture::write(source, record);
            const auto invalid = anvil::import_world(source, bundle, input);
            require(!invalid && invalid.error().contains("InhabitedTime"), "no type coercion or wraparound");
        }
        state.level(main_level).chunks.front().inhabited_time = -1;
        require(!anvil::export_world(state, bundle, dir.root / "bad", {.expected_entity_namespace = space}) &&
                !fixture::fs::exists(dir.root / "bad"), "negative counter cannot reach disk");
    }
}

CIRCUIT_TEST("Anvil keeps separate inhabited times at identical coordinates across three dimensions") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        fixture::Directory dir;
        auto state = world();
        state.level(main_level).chunks.front().inhabited_time = 1853;
        state.level(DimensionId::the_nether).chunks.push_back({.pos = {0, 0}, .inhabited_time = 208});
        state.level(DimensionId::the_end).chunks.push_back({.pos = {0, 0}, .inhabited_time = std::numeric_limits<std::int64_t>::max()});
        const auto target = dir.root / "all";
        require(anvil::export_world(state, bundle, target, {.expected_entity_namespace = space, .write_dimensions = true}).has_value(),
                "write three dimensions");
        const auto got = anvil::import_world(target, bundle, {.entity_namespace = space, .read_dimensions = true});
        require(got && got->report.chunks == 3, got ? "three columns" : got.error());
        for (auto dim : circuit::contracts::level_order)
            require(got->state.level(dim).chunks.at(0).inhabited_time == state.level(dim).chunks.at(0).inhabited_time, "own time");
    }
}
} // namespace
