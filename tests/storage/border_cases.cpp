// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;

CIRCUIT_TEST("checkpoint marker 296 keeps a moving world border and no other world has it") {
    for (const auto* game : {"java-1.21.4", "java-1.21.8"}) {
        storage::Checkpoint c{game, std::string(portal_rules), 41, {}, {}};
        c.state.entity_namespace = circuit::entity::Uuid{14, 55};
        c.state.next_entity_id = 1;
        const auto before = c;
        require(storage::encode_checkpoint(c).at(10) != std::byte{1} ||
                storage::encode_checkpoint(c).at(11) != std::byte{40}, "unmarked at the default");
        auto& border = c.state.border;
        border.x = 40.5;
        border.rest(300);
        border.move(20, 60000);
        border.advance(1234);
        border.warning_blocks = 9;
        const auto bytes = storage::encode_checkpoint(c);
        require(bytes.at(10) == std::byte{1} && bytes.at(11) == std::byte{40}, "marker 296");
        require(storage::decode_checkpoint(bytes) == c, "every field");
        require(!first_difference(before.state, c.state).empty() && digest(before.state) != digest(c.state), "part of the world");
        border.elapsed = border.duration;
        bool refused{};
        try { (void)storage::encode_checkpoint(c); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "a finished move is not stored as one");
    }
}
} // namespace
