// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/conduit.hpp>
#include <circuit/server/anvil.hpp>
#include "../../src/server/sensor_data.hpp"

namespace {
using namespace circuit::test;
namespace fixture = circuit::test::column_fixture;
namespace anvil = circuit::server::anvil;
namespace server = circuit::server;
using fixture::Tag;

CIRCUIT_TEST("Anvil and client conduit tags retain only the optional target") {
    constexpr BlockPos p{7, 74, 3};
    constexpr circuit::entity::Uuid space{72, 54};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool linked : {false, true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        WorldDump world;
        world.entity_namespace = space;
        world.next_entity_id = 1;
        auto& level = world.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {0, 0}});
        level.blocks.emplace_back(p, registry_block("conduit").raw());
        level.next_block_entity_order = 1;
        auto& box = level.block_entities.emplace_back(p, BlockEntity{}).second;
        box.kind = BlockType::other;
        conduit::State state{.short_after = 2401, .active = true};
        if (linked) state.target = circuit::entity::Uuid{0x0d110ad0977b4bd5ULL, 0x9cc0918a8d0b9464ULL};
        box.conduit = conduit::Record(state);
        fixture::Directory dir;
        const auto path = dir.root / "core";
        auto saved = anvil::export_world(world, bundle, path, {.expected_entity_namespace = space});
        require(saved.has_value(), "export active conduit");
        const auto column = fixture::read(path);
        const auto& row = column.find("block_entities")->items().at(0);
        require(bool(row.find("components")) == (bundle.protocol == 772) &&
                bool(row.find("Target")) == linked && !row.find("active") && !row.find("short_after"), "cold fields");
        auto expected = Tag::compound();
        if (linked) expected.set("Target", Tag::int_array({219220688, -1753527339, -1665101430, -1928620956}));
        require(server::conduit_data(state, bundle.protocol) == expected, "update tag and signed words");
        auto cold = anvil::import_world(path, bundle, {.entity_namespace = space, .read_flat_biome = true});
        box.conduit = conduit::Record({.target = state.target});
        require(cold && cold->state.overworld().block_entities.at(0).second == box, "runtime clocks reset");
        for (const auto& bad : {Tag::int_array({1, 2, 3}), Tag::int_array({1, 2, 3, 4, 5}), Tag::string("uuid")}) {
            auto damaged = row;
            damaged.set("Target", bad);
            require(!server::read_conduit_data(damaged, bundle.protocol), "bad target");
        }
        auto unknown = row;
        unknown.set("foreign", Tag::byte(1));
        require(!server::read_conduit_data(unknown, bundle.protocol), "reject unknown fields without discarding them");
    }
}
} // namespace
