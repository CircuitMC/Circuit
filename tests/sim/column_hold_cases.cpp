// SPDX-License-Identifier: AGPL-3.0-only
#include "transit.hpp"
#include <algorithm>

// ring_hopper and spawn_radius_rings record the same on both official servers.
namespace {
using namespace circuit::test;
using namespace circuit::test::transit;
constexpr auto games = {"java-1.21.4", "java-1.21.8"};
using circuit::contracts::TicketType;

ChunkLevel level_of(const WorldDump& state, ChunkPos pos) {
    for (const auto& c : state.overworld().chunks)
        if (c.pos == pos) return c.level;
    return ChunkLevel::unloaded;
}

CIRCUIT_TEST("a ticking hopper keeps its column for one turn after the ticket is gone") {
    constexpr ChunkPos home{20, 0};
    for (auto game : games)
        for (const bool hopper : {false, true}) {
            Transit world(game);
            world.config.chunk_lifecycle = rt::ChunkLifecycle::live;
            world.open(world.advance({}));
            world.advance(world.admit({ticket(2, home, 1)}));
            world.advance(world.admit({place({328, 64, 8}, hopper ? blocks::hopper() : blocks::stone())}));
            for (int i = 0; i < 3; ++i) world.advance({});
            auto state = world.advance(world.admit({RemoveTicket{2}}));
            require((level_of(state, home) != ChunkLevel::unloaded) == hopper, "only the hopper holds its column");
            state = world.advance({});
            require(level_of(state, home) == ChunkLevel::unloaded, "and for one turn only");
        }
}

CIRCUIT_TEST("entities of a column raised to entity ticking start one turn later") {
    constexpr ChunkPos home{20, 0};
    for (auto game : games)
        for (const bool raised : {false, true}) {
            Transit world(game);
            world.config.chunk_lifecycle = rt::ChunkLifecycle::live;
            world.open(world.advance({}));
            // Level 32 ticks blocks, 31 entities.
            world.advance(world.admit({AddTicket{2, home, 0, TicketType::forced, static_cast<std::uint8_t>(raised ? 32 : 31)}}));
            auto state = world.advance({});
            Entity drop{EntityKind::item};
            drop.id = {50};
            drop.uuid = {50, 7};
            drop.position = {328.5, 80., 8.5};
            drop.seeded = true;
            drop.item().stack = {circuit::gameplay::items::coal, 1};
            drop.last_tick = state.time;
            state.next_entity_id = 51;
            state.level(surface).entities.push_back(drop);
            world.open(state);
            const auto y = [](const WorldDump& s) { return s.overworld().entities.at(0).position.y; };
            state = world.advance({});
            require((y(state) < 80.) == !raised, "only entity ticking moves it");
            const auto before = y(state);
            state = world.advance(world.admit({AddTicket{3, home, 0, TicketType::forced, 31}}));
            require((y(state) < before) == !raised, "the turn of the change passes without the newcomers");
            state = world.advance({});
            require(y(state) < before, "then they tick");
        }
}
} // namespace
