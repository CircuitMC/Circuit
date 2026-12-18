// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/storage/world_directory.hpp>
#include <limits>
#include <set>
#include <stdexcept>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
namespace protocol = circuit::protocol;
using namespace storage::detail;
using storage::Checkpoint;
constexpr auto ow = DimensionId::overworld;
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
constexpr circuit::entity::Uuid ns{72, 35};
constexpr ChunkKey left{ow, {}}, right{ow, {1, 0}};

Checkpoint drops(const char* id) {
    Checkpoint c{id, std::string(portal_rules), 7, {}, {}};
    c.state.entity_namespace = ns;
    c.state.next_entity_id = 1;
    auto& level = c.state.level(ow);
    for (auto pos : {left.pos, right.pos}) level.chunks.push_back({pos, 1, ChunkLevel::unloaded, 34, 34});
    for (double x : {0.5, 2.5, 16.25}) {
        auto& e = level.entities.emplace_back();
        e.position = {x, 10, 1};
        e.id = {c.state.next_entity_id++};
        e.uuid = {31, e.id.value};
        e.item().stack = {items::stone, 2};
        e.item().pickup_delay = 15;
    }
    return c;
}

CIRCUIT_TEST("gravity-free items cannot fall through older entity and checkpoint paths") {
    for (auto id : releases) {
        auto c = drops(id);
        auto& l = c.state.level(ow);
        l.chunks.pop_back();
        l.entities.pop_back();
        auto& e = l.entities.front();
        e.item().no_gravity = true;
        require(!e.has_active_kind() && !e.has_active_kind(player_rules) && !e.has_active_kind(portal_rules),
                "unavailable motion and unversioned export must not consume this state");
        require(!saving_format(c), "cannot save without the dedicated item marker");
        bool refused{};
        try { (void)encode_column(l, 55); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "column encoding cannot lose the flag");
    }
}
} // namespace
