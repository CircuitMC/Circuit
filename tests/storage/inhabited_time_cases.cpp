// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/protocol/framing.hpp>
#include <algorithm>
#include <limits>

namespace {
using namespace circuit::test;
using namespace circuit::storage;
using namespace circuit::storage::detail;
namespace protocol = circuit::protocol;
constexpr auto primary = DimensionId::overworld;

Checkpoint world(const char* id) {
    Checkpoint c{id, std::string(portal_rules), 39, {}, {}};
    c.state.entity_namespace = circuit::entity::Uuid{49, 112};
    c.state.next_entity_id = 1;
    c.state.level(primary).chunks.push_back({.pos = {1, 1}, .generation = 1});
    return c;
}

CIRCUIT_TEST("marker 113 stores only nonzero inhabited state and restores legacy bytes after clearing it") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = world(id);
        auto& column = c.state.level(primary).chunks.front();
        const auto old = saving_format(c).value();
        const auto legacy = encode_checkpoint(c);
        const auto plain = checkpoint_body(c);
        require(old.wire() == 55 && decode_checkpoint(legacy) == c, "zero has no marker");
        for (std::int64_t value : {std::int64_t{1}, std::int64_t{1853}, std::numeric_limits<std::int64_t>::max()}) {
            column.inhabited_time = value;
            const auto layout = saving_format(c).value();
            const auto bytes = encode_checkpoint(c);
            require(layout.inhabited_time && layout.wire() == 113 && bytes.at(11) == std::byte{113} &&
                    bytes.at(15) == std::byte{55} && decode_checkpoint(bytes) == c, "signed Long range");
            require(checkpoint_body(c).size() == plain.size() + protocol::Writer{}.varlong(value).bytes().size(),
                    "minimal VarLong stored next to reload clocks");
        }
        bool threw{};
        try { (void)encode_header(c, old); }
        catch (const std::invalid_argument&) { threw = true; }
        require(threw, "an old layout cannot drop the counter");
        c.rules_id = player_rules;
        require(!saving_format(c), "inactive rules");
        c.rules_id = portal_rules;
        column.inhabited_time = -1;
        require(!saving_format(c), "negative counter");
        column.inhabited_time = 0;
        require(encode_checkpoint(c) == legacy && checkpoint_body(c) == plain, "old bytes restored");
        auto redundant = old;
        redundant.inhabited_time = true;
        bool unsupported{};
        require(!decode_header(encode_header(c, redundant), {}, true, &unsupported) && unsupported,
                "sealed but redundant marker cannot fall back to a world without it");
    }
}

CIRCUIT_TEST("inhabited time belongs to its own dimension and rejects malformed or unmarked column payloads") {
    for (auto dim : circuit::contracts::level_order) {
        circuit::gameplay::LevelDump level;
        level.dimension = dim;
        level.chunks.push_back({.pos = {-1, 0}, .generation = 1, .inhabited_time = 1853});
        const ChunkKey key{dim, {-1, 0}};
        const auto good = encode_column(level, 55);
        require(good.at(11) == std::byte{113} && good.at(15) == std::byte{55} && decode_column(good, key, 55) == level,
                "local marker and saved counter");
        const auto target = protocol::Writer{}.varlong(1853).take();
        auto bad = good;
        const auto found = std::ranges::search(bad, target);
        require(!found.empty() && target.size() == 2, "observed two-byte value");
        const auto offset = static_cast<std::size_t>(found.begin() - bad.begin());
        bad[offset + 1] = std::byte{};
        require(!decode_column(bad, key, 55), "overlong VarLong");
        bad = good;
        bad.erase(bad.begin() + 8, bad.begin() + 12);
        require(!decode_column(bad, key, 55), "missing marker");
        bad = good;
        bad.resize(offset + 1);
        require(!decode_column(bad, key, 55), "truncated counter");
        level.chunks.front().biomes = circuit::gameplay::ColumnBiomes::create(dim, {"minecraft:plains"}, {}).value();
        const auto with_biome = encode_column(level, 55);
        require(with_biome.at(11) == std::byte{113} && with_biome.at(15) == std::byte{75} &&
                decode_column(with_biome, key, 55) == level, "marker 75 retains its own payload");
    }
}
} // namespace
