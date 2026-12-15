// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;

CIRCUIT_TEST("server diagnostics can be disabled without changing events, player inventories or recovery") {
    constexpr BlockPos p{15, 0, 2};
    constexpr PlayerKey key{3, 4};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        auto server = runtime::server_engine_factory()(bundle, 7, {}, nullptr);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, nullptr);
        Admissions admit;
        bool hidden = false, fired = false;
        const auto step = [&](std::vector<CommandBody> batch = {}) {
            const auto commands = admit(std::move(batch));
            server->advance(commands);
            oracle->advance(commands);
            require(server->trace().empty(), "the server never publishes a diagnostic trace");
            require(server->dump() == oracle->dump() && server->persistence() == oracle->persistence(), "checkpoint contents");
            require(server->changes() == oracle->changes() && server->events() == oracle->events(), "ordered output");
            require(server->player(key) == oracle->player(key) && !server->player({5, 6}), "owned inventory lookup");
            hidden |= oracle->trace().size() > oracle->events().size();
            fired |= !of_kind(server->events(), TraceKind::level_event).empty();
        };
        step({ticket(1, {0, 0}, 1), SetPlayerSlot{key, 36, {items::stone, 1}}});
        const auto owned = server->player(key);
        require(owned && owned->player == key, "inventory created");
        step({place(p, blocks::dispenser(Direction::east)), insert(p, 0, items::stone, 1)});
        step({place(p.relative(Direction::west), blocks::redstone_block())});
        step();
        const auto saved = server->dump();
        server = runtime::server_engine_factory()(bundle, 7, {}, &saved);
        require(server->trace().empty() && server->events().empty() && server->player(key) == owned, "fresh publication");
        step();
        step({SetPlayerSlot{key, 36, {}}});
        step();
        require(hidden && fired && !server->player(key) && owned->slots[36].count == 1, "fired after restore, retained old inventory");
    }
}
} // namespace
