// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace circuit;
using test::require;
namespace blocks = gameplay::registry;

struct Report {
    std::string_view release;
    std::int32_t protocol;
    std::uint32_t blocks, states;
    std::string_view digest;
};

// Only these totals and hashes come from the official reports. See
// docs/PROTOCOL_DATA.md for the independent extraction procedure.
constexpr Report reports[]{
    {"1.21.4", 769, 1095, 27866, "b40b69a8462e654fd454c333baeabe081aa4917d873fc8c2bb1106db9866c38a"},
    {"1.21.8", 772, 1105, 27946, "7343f01df0abae387788c62411cf3ffdf329ae0651e35561c76bc7f13f2b6c37"},
};
} // namespace

CIRCUIT_TEST("each wire state names exactly the properties and default reported by its release") {
    require(blocks::block_count() == 1106 && blocks::state_count() == 27958, "union of the reported schemas and states");
    std::vector<std::int32_t> first_wire(blocks::state_count() + 1, -1);
    std::uint32_t shared = 0, remapped = 0;
    for (const auto& report : reports) {
        const auto release = report.release;
        const auto* content = protocol::ContentTables::for_protocol(report.protocol);
        require(content && content->block_count() == report.blocks, "protocol block count");
        require(blocks::wire_state_count(release) == report.states &&
                content->state_count() == static_cast<std::int32_t>(report.states), "wire state count");
        require(!blocks::from_wire(release, -1) && !blocks::from_wire(release, content->state_count()), "out-of-range wire IDs");
        std::vector<bool> seen(first_wire.size());
        std::vector<bool> defaults(blocks::block_count());
        std::string table;
        for (std::int32_t wire = 0; wire < content->state_count(); ++wire) {
            const auto state = blocks::from_wire(release, wire);
            require(state && *state && *state < seen.size() && !seen[*state], "unique in-range state");
            seen[*state] = true;
            auto& previous = first_wire[*state];
            if (previous < 0) {
                previous = wire;
            } else {
                ++shared;
                if (previous != wire) ++remapped;
            }
            require(blocks::to_wire(release, *state) == wire, "inverse wire ID");

            const auto id = blocks::block_of(*state);
            const auto entry = content->state(wire);
            require(id && *id < defaults.size() && entry && entry->block.starts_with("minecraft:") &&
                    blocks::find_block(release, entry->block) == id, "block schema");
            auto properties = blocks::properties(*state);
            require(std::ranges::is_permutation(entry->properties, properties), "complete property set");
            std::ranges::reverse(properties);
            require(blocks::state_of(*id, properties) == state && content->state_id(entry->block, properties) == wire,
                    "rebuild the state in both registries with reversed property order");

            const auto selected = blocks::block(*id).default_state == *state;
            if (selected) {
                defaults[*id] = true;
                require(blocks::state_of(*id, {}) == state && content->default_state(entry->block) == wire, "same default");
            }
            table += std::format("{}\t{}\t{}\n", wire, static_cast<unsigned>(selected), blocks::notation(*state));
        }
        require(std::ranges::count(defaults, true) == report.blocks, "one default per reported block");
        const auto digest = storage::sha256_hex(std::as_bytes(std::span(table)));
        require(digest == report.digest, std::format("{} block state report digest {}", release, digest));
        for (std::uint32_t state = 0; state < seen.size(); ++state)
            require(seen[state] == blocks::to_wire(release, state).has_value(), "release membership in both directions");
    }
    // Internal state zero is reserved. Every other entry must have a wire ID.
    require(std::ranges::count(first_wire, -1) == 1, "no states outside the two reports");
    require(shared == 27854 && remapped == 25803, "cross-release membership and changes of wire ID");
}
