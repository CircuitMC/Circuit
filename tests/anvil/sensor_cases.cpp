// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/vibration.hpp>
#include <circuit/server/anvil.hpp>
#include "../../src/server/sensor_data.hpp"

namespace {
using namespace circuit::test;
namespace fixture = circuit::test::column_fixture;
namespace anvil = circuit::server::anvil;
using fixture::Tag;
using fixture::TagType;

CIRCUIT_TEST("Anvil sensor selectors retain both UUIDs and independent event and delay fields") {
    constexpr BlockPos at{0, 0, 0};
    constexpr circuit::entity::Uuid space{15, 14};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (auto name : {"sculk_sensor","calibrated_sculk_sensor"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto type = registry::find_block(bundle.schema.content_release, name).value();
        WorldDump world;
        world.entity_namespace = space;
        world.next_entity_id = 1;
        auto& level = world.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {0, 0}});
        level.blocks.emplace_back(at, BlockState::registered(registry::block(type).default_state).raw());
        level.next_block_entity_order = 1;
        auto& be = level.block_entities.emplace_back(at, BlockEntity{}).second;
        be.kind = BlockType::other;
        namespace v = circuit::gameplay::vibration;
        namespace server = circuit::server;
        const bool tuned = std::string_view(name).starts_with("calibrated");
        v::Sensor sensor{.calibrated = tuned, .last = 15};
        const anvil::ExportOptions out{.expected_entity_namespace = space};
        const anvil::ImportOptions in{.entity_namespace = space, .read_flat_biome = true};
        for (bool selected : {true, false}) {
            auto& e = sensor.pending.emplace();
            e.signal = {v::Event::projectile_land, {4.5,.5,.5}, {1,UINT64_MAX}, {UINT64_MAX,2}};
            e.distance = 4.f;
            if (selected) e.tick = 1;
            else e.delay = 3;
            be.sensor = v::SensorRecord(sensor);
            fixture::Directory dir;
            const auto path = dir.root / "stored";
            const auto saved = anvil::export_world(world, bundle, path, out);
            require(saved.has_value(), saved ? "" : saved.error());
            const auto column = fixture::read(path);
            const auto& row = column.find("block_entities")->items().at(0);
            const auto* listener = row.find("listener");
            require(listener && *listener->find("event_delay") == Tag::int_(selected ? 0 : 3) &&
                    *listener->find("selector")->find("tick") == Tag::long_(selected ? 1 : -1), "independent clocks");
            const auto& event = *(selected ? listener->find("selector") : listener)->find("event");
            require(*event.find("game_event") == Tag::string("minecraft:projectile_land") &&
                    event.find("source") && event.find("projectile_owner"), "source and indirect owner");
            const auto loaded = anvil::import_world(path, bundle, in);
            require(loaded && loaded->state.overworld().block_entities.at(0).second == be, "listener reload");
            auto bad = row;
            bad.set("last_vibration_frequency", Tag::int_(16));
            require(!server::read_sensor_data(bad, bundle.protocol, tuned), "frequency outside range");
            bad = row;
            auto mixed = *listener;
            mixed.set("event_delay", Tag::int_(selected ? 1 : 0));
            bad.set("listener", std::move(mixed));
            require(!server::read_sensor_data(bad, bundle.protocol, tuned), "mismatched listener state");
        }
    }
}
} // namespace
