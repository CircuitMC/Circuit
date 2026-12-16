// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
constexpr auto ow = DimensionId::overworld;
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};

CIRCUIT_TEST("item rotation distinguishes signed zeros in storage without extra numeric changes") {
    WorldDump a;
    auto& e = a.level(ow).entities.emplace_back();
    e.id = {1};
    e.item().stack = {items::stone, 1};
    e.position = {-0.25, 8, 2};
    for (auto axes : {ItemRotation{-0.0f, 0}, ItemRotation{0, -0.0f}, ItemRotation{0, 0.25f}}) {
        auto b = a;
        b.level(ow).entities.front().item().rotation = axes;
        require(digest(a) != digest(b), "both signs and axes enter the digest");
        require(runtime::changes_between(a, b).entities.empty() == (axes == ItemRotation{}), "numeric feed");
        require(runtime::persistence_between(a, b) == runtime::PersistenceChanges{false, {}, {{ow, {-1, 0}}}},
                "rotated drop dirties its owning column");
    }
}

WorldDump initial() {
    WorldDump state;
    state.entity_namespace = circuit::entity::Uuid{11, 79};
    state.next_entity_id = 1;
    return state;
}

CIRCUIT_TEST("item rotation follows the persistent drop across a column and logical rekey") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, identity_rules);
        auto engine = restore_engine(bundle, 7, initial());
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 1)}));
        engine->advance(admit({SpawnItem{{15.5, 20, 2}, {}, {items::stone, 1}}}));
        auto state = engine->dump();
        auto& e = state.level(ow).entities.at(0);
        e.item().rotation = {-0.0f, 9.125f};
        e.velocity.x = 1;
        const auto uuid = e.uuid;
        const auto bits = e.item().rotation.bits();
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, &state);
        const auto step = [&](std::vector<CommandBody> batch) {
            engine = restore_engine(bundle, 7, state);
            const auto input = admit(std::move(batch));
            engine->advance(input);
            oracle->advance(input);
            state = engine->dump();
            require(state == oracle->dump() && engine->persistence() == oracle->persistence() && engine->trace() == oracle->trace(),
                    "restored strict follows uninterrupted reference");
            const auto& survivor = state.overworld().entities.at(0);
            require(survivor.uuid == uuid && survivor.item().rotation.bits() == bits, "same drop and exact angles");
        };
        step({});
        require(state.overworld().entities.front().position.x >= 16, "crossed the column edge");
        step({RemoveTicket{1}});
        step({ticket(2, {1, 0}, 0)});
        step({});
        require(state.overworld().entities.front().id == EntityId{2}, "logical id was replaced on reload");
    }
}

CIRCUIT_TEST("item rotation survives a merge on the retained entity for both stack orders and ties") {
    for (auto id : versions) for (std::uint8_t count : {1, 2, 3}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, identity_rules);
        auto engine = restore_engine(bundle, 7, initial());
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 0)}));
        const Vec3 p{4, 32, 4};
        engine->advance(admit({SpawnItem{p, {}, {items::stone, count}}, SpawnItem{p, {}, {items::stone, 2}}}));
        auto start = engine->dump();
        auto& items = start.level(ow).entities;
        items.at(0).item().rotation = {20, 3};
        items.at(1).item().rotation = {-30, 5};
        // On the merge tick the first drop falls more than its height.
        // The second catches up and joins the first in the equal-size case.
        const auto& kept = items[count >= 2 ? 0 : 1];
        engine = restore_engine(bundle, 7, start);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, &start);
        for (int t = 0; t < 40; ++t) {
            engine->advance({});
            oracle->advance({});
            const auto state = engine->dump();
            require(state == oracle->dump() && engine->trace() == oracle->trace(), "same merge history");
            if (state.overworld().entities.size() != 1) continue;
            const auto& survivor = state.overworld().entities.front();
            require(survivor.uuid == kept.uuid && survivor.item().rotation == kept.item().rotation &&
                    survivor.item().stack.count == count + 2, "surviving entity keeps both angles");
            break;
        }
        require(engine->dump().overworld().entities.size() == 1, "one merged drop");
    }
}
} // namespace
