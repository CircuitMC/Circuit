// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/bundle_fixture.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>

namespace {
using namespace circuit::test;
using namespace circuit::test::bundle_fixture;
namespace rt = circuit::runtime;
namespace store = circuit::storage;

CIRCUIT_TEST("bundle selected stacks survive a cold menu, a recorded hand drop and the next reload") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Bags h(id);
        const auto initial = h.bag({{items::stone, 3}, {items::dirt, 2}, {items::egg, 4}});
        const auto after = h.bag({{items::stone, 3}, {items::egg, 4}});
        const auto last = h.bag({{items::stone, 3}});
        store::Checkpoint checkpoint{id, std::string(portal_rules), 19, {}, {}};
        auto& world = checkpoint.state;
        world.entity_namespace = ns;
        world.next_entity_id = 1;
        auto& owner = world.players.emplace_back();
        owner.player = owner_key;
        owner.avatar.emplace().position = feet;
        owner.slots[36] = initial;
        rt::EngineOptions options;
        options.data = h.data;
        options.overworld_floor_y = 63;
        auto oracle = circuit::oracle::oracle_engine_factory()(h.bundle, 19, options, &world);
        auto strict = rt::strict_engine_factory()(h.bundle, 19, options, &world);
        auto server = rt::server_engine_factory()(h.bundle, 19, options, &world);
        Admissions accept;
        const auto frame = [&](std::vector<CommandBody> commands) {
            const TickInput tick{oracle->time() + 1, accept(std::move(commands))};
            const auto replay = decode_tick_input(encode_tick_input(tick)).value();
            require(tick == replay, "the highlighted index is part of the input");
            oracle->advance(tick.commands);
            strict->advance(replay.commands);
            server->advance(replay.commands);
            world = oracle->dump();
            require(world == strict->dump() && world == server->dump() && strict->events() == oracle->events() &&
                    strict->events() == server->events(), "cold and live menus agree");
        };
        const auto reopen = [&] {
            const auto bytes = store::encode_checkpoint(checkpoint);
            const auto loaded = store::decode_checkpoint(bytes, {.expected_entity_namespace = ns}).value();
            require(loaded == checkpoint && store::encode_checkpoint(loaded) == bytes, "stable nested bytes");
            strict = rt::strict_engine_factory()(h.bundle, 19, options, &loaded.state);
            require(strict->dump() == world, "open the exact committed state");
        };
        frame({ticket(1, {}, 0)});
        frame({PlayerPresence{owner_key, feet}, click(36, true, 1)});
        require(world.players.front().cursor == ItemStack{items::dirt, 2} && world.players.front().slots[36] == after,
                "the chosen stack rests on the cursor");
        reopen();
        frame({PlayerPresence{owner_key, feet}, click(37), drop(1)});
        const auto& drops = world.level(DimensionId::overworld).entities;
        require(world.players.front().cursor.empty() && world.players.front().slots[36] == last &&
                world.players.front().slots[37] == ItemStack{items::dirt, 2} && drops.size() == 1 &&
                drops.front().item().stack == ItemStack{items::egg, 4}, "no loss or duplicated items");
        reopen();
        frame({PlayerPresence{owner_key, feet}});
    }
}
} // namespace
