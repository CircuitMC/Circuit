// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/codec.hpp>
#include <stdexcept>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;

CIRCUIT_TEST("coarse scheduled keys keep checkpoint 55 and ordinary column bytes") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {player_rules, portal_rules}) {
            storage::Checkpoint c{id, std::string(rules), 5, {}, {}};
            c.state.next_entity_id = 1;
            c.state.entity_namespace = circuit::entity::Uuid{7, 1};
            const ChunkKey key{DimensionId::overworld, {}};
            auto& l = c.state.level(key.dimension);
            l.chunks.push_back({key.pos, 1, ChunkLevel::unloaded});
            l.ticks.push_back({TickList::block, {{0, 3, 0}, BlockType::other, 41, 1, 0}});
            l.next_suborder = 1;
            const auto bytes = storage::encode_checkpoint(c);
            const auto column = storage::detail::encode_column(l, 55);
            auto detached = l;
            detached.next_suborder = 0; // Counters belong to the complete level header.
            require(bytes.at(11) == std::byte{55} && storage::decode_checkpoint(bytes) == c, "plain player history");
            require(storage::detail::decode_column(column, key, 55) == detached, "coarse job has no inferred identity");
            l.ticks.front().tick.registry_target = 0;
            require(storage::encode_checkpoint(c) == bytes && storage::detail::encode_column(l, 55) == column,
                    "a zero target preserves both encodings");
        }
    }
}

using namespace storage::detail;
constexpr ChunkKey target_key{DimensionId::overworld, {-1, 0}};
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};

storage::Checkpoint snapshot(const char* id) {
    storage::Checkpoint c{id, std::string(portal_rules), 37, {}, {}};
    c.state.entity_namespace = circuit::entity::Uuid{11, 3};
    c.state.next_entity_id = 1;
    c.state.time = 56;
    auto& l = c.state.level(target_key.dimension);
    l.chunks.push_back({target_key.pos, 3, ChunkLevel::unloaded, 34, 34, 50});
    constexpr BlockPos pos{-1, 0, 0};
    l.ticks = {{TickList::block, {pos, BlockType::other, 50, -2, 0, registry_tick_target(registry_block("oak_leaves"))}},
               {TickList::block, {pos, BlockType::other, 51, 2, 1, registry_tick_target(registry_block("birch_leaves"))}},
               {TickList::block, {{-2, 0, 0}, BlockType::other, 52, 0, 2}},
               {TickList::block, {pos, BlockType::repeater, 53, 0, 3}},
               {TickList::fluid, {pos, BlockType::other, 54, 0, 4}}};
    l.next_suborder = 5;
    return c;
}

CIRCUIT_TEST("registry jobs coexist with historical keys and fluid ticks in complete and split saves") {
    for (auto id : versions) {
        auto c = snapshot(id);
        const auto& l = c.state.overworld();
        const auto first = storage::encode_checkpoint(c);
        const auto column = encode_column(l, 55);
        auto detached = l;
        detached.next_suborder = 0;
        require(first.at(11) == std::byte{66} && first.at(15) == std::byte{55} &&
                    storage::decode_checkpoint(first) == c, "the target persists without its original block");
        require(column.at(11) == std::byte{66} && decode_column(column, target_key, 55) == detached, "exact column targets");
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        std::vector<std::vector<storage::ColumnSections>> sections(1);
        sections.front().resize(1);
        require(storage::encode_checkpoint(c, sections, bundle, nullptr) == first, "section projection has the identical queue");

        auto& end = c.state.level(DimensionId::the_end);
        end.chunks.push_back({{}, 3, ChunkLevel::unloaded, 34, 34, 50});
        auto& e = end.entities.emplace_back();
        e.id = {c.state.next_entity_id++};
        e.uuid = {13, 1};
        e.item().stack = {items::stone, 1};
        e.item().no_gravity = true;
        e.item().portal.returning = true;
        const auto nested = storage::encode_checkpoint(c);
        require(nested.at(11) == std::byte{66} && nested.at(15) == std::byte{65} && nested.at(19) == std::byte{64} &&
                    nested.at(23) == std::byte{62} && nested.at(27) == std::byte{55} &&
                    storage::decode_checkpoint(nested) == c, "registry ticks wrap independent return, gravity and portal markers");
        require(encode_column(end, 55).at(11) == std::byte{65}, "a column without a registry target retains its old version");
    }
}

CIRCUIT_TEST("unrepresentable registry keys fail before writing and sealed incompatible snapshots fail closed") {
    for (auto id : versions) {
        const auto sample = snapshot(id);
        const auto reject = [&](auto change) {
            auto c = sample;
            change(c, c.state.level(target_key.dimension));
            require(!saving_format(c), "reject an invalid or ambiguous target");
        };
        reject([](auto& c, auto&) { c.rules_id = player_rules; });
        reject([](auto& c, auto&) { c.state.entity_namespace.reset(); });
        reject([](auto&, auto& l) { l.ticks[0].tick.registry_target = 0; });
        reject([](auto&, auto& l) { l.ticks[1].tick.registry_target = 0; });
        reject([](auto&, auto& l) { l.ticks[0].tick.registry_target = l.ticks[1].tick.registry_target; });
        reject([](auto&, auto& l) { l.ticks[0].tick.registry_target = registry_tick_target(registry_block("dirt")); });
        reject([](auto&, auto& l) { l.ticks[0].tick.registry_target = UINT32_MAX; });
        reject([](auto&, auto& l) { l.ticks[3].tick.registry_target = l.ticks[0].tick.registry_target; });
        reject([](auto&, auto& l) { l.ticks.back().tick.registry_target = l.ticks[0].tick.registry_target; });
        reject([](auto&, auto& l) { l.chunks.clear(); });
        reject([](auto&, auto& l) { l.ticks[0].tick.pos.y = 320; });
        reject([](auto&, auto& l) { l.ticks[0].tick.pos.x = INT32_MIN; });

        auto changed = storage::encode_checkpoint(sample);
        auto rules = std::ranges::search(changed, circuit::protocol::as_bytes(portal_rules));
        require(!rules.empty(), "find the exact rules ID");
        rules.end()[-1] = std::byte{'4'};
        changed.resize(changed.size() - 32);
        const auto hex = storage::sha256_hex(changed);
        for (std::size_t i = 0; i < hex.size(); i += 2)
            changed.push_back(std::byte(std::stoi(hex.substr(i, 2), nullptr, 16)));
        bool unsupported{};
        require(!decode_header(changed, {}, true, &unsupported) && unsupported, "a sealed future key cannot fall back to v14");
    }
}

CIRCUIT_TEST("marked registry columns reject hidden, overlong and unused target fields") {
    auto c = snapshot("java-1.21.8");
    auto& l = c.state.level(target_key.dimension);
    l.ticks.resize(1);
    const auto data = encode_column(l, 55);
    const auto reject = [&](const auto& bytes) { require(!decode_column(bytes, target_key, 55), "reject ambiguous column"); };
    auto hidden = data;
    hidden.erase(hidden.begin() + 8, hidden.begin() + 12);
    reject(hidden);
    auto repeated = data;
    repeated.insert(repeated.begin() + 8, data.begin() + 8, data.begin() + 12);
    reject(repeated);
    const auto field = std::ranges::search(data, circuit::protocol::as_bytes("ticks"));
    require(!field.empty(), "find the tick field");
    const auto length = static_cast<std::size_t>(field.end() - data.begin());
    const auto size = std::to_integer<std::size_t>(data.at(length));
    const auto last = length + size;
    require(size > 18 && size < 127 && last < data.size(), "one short entry with a target");
    auto overlong = data;
    overlong.at(last) |= std::byte{128};
    overlong.insert(overlong.begin() + last + 1, std::byte{0});
    overlong.at(length) = std::byte(size + 1);
    reject(overlong);
    auto truncated = data;
    truncated.at(last) |= std::byte{128};
    reject(truncated);
    l.ticks.front().tick.registry_target = 0;
    auto unused = encode_column(l, 55);
    unused.insert(unused.begin() + 8, data.begin() + 8, data.begin() + 12);
    unused.insert(unused.begin() + length + 1 + 18, std::byte{0});
    unused.at(length) = std::byte{19};
    reject(unused);
}

CIRCUIT_TEST("only owners with work remain physical and stale target generations cannot authorize fallback") {
    for (auto id : versions) {
        auto c = snapshot(id);
        auto& l = c.state.level(target_key.dimension);
        l.ticks.resize(1);
        l.chunks.push_back({{}, 4, ChunkLevel::unloaded, 34, 34, 50});
        const auto target = l.ticks[0].tick.registry_target;
        l.ticks[0].tick.registry_target = 0;
        MemoryFilesystem fs;
        const Path root = "/ticks";
        std::set<std::string> damaged;
        const std::set<ChunkKey> none, touched{target_key};
        const auto stage = [&](const ColumnIndex& old, const std::set<ChunkKey>* dirty) {
            return stage_columns(fs, root, 1, c, old, dirty, damaged, storage::FlatColumns{}).value();
        };
        const auto check = [&](const storage::detail::Generation& generation, bool stale = false) {
            bool unsupported{};
            ColumnIndex index;
            const auto got = load_columns(fs, root, 1, generation.bytes, 55, index, unsupported, damaged);
            if (stale)
                require(!got && unsupported && got.error().contains("registry tick marker"), "stale generation cannot roll back");
            else
                require(got && *got == c && !unsupported && index == generation.columns && damaged.empty(), "exact generation");
        };
        const auto first = stage({}, nullptr);
        check(first);
        require(first.columns.size() == 1 && first.columns.contains(target_key), "coarse work keeps its own column");
        require(prepare_column_files(fs, root, c, first.columns, none, storage::FlatColumns{}).has_value(), "prepare old state");
        l.ticks[0].tick.registry_target = target;
        check(stage(first.columns, &none), true);
        const auto next = stage(first.columns, &touched);
        check(next);
        require(next.columns.size() == 1 && next.columns != first.columns, "changing only the key changes its physical file");
        check(stage(next.columns, &none));
        l.ticks[0].tick.registry_target = 0;
        check(stage(next.columns, &none), true);
        const auto old = stage(next.columns, &touched);
        check(old);
        require(old.columns == first.columns && old.bytes == first.bytes, "old bytes return after clearing the last identity");
        l.ticks.clear();
        const auto empty = stage(old.columns, &touched);
        check(empty);
        require(empty.columns.empty(), "the last job drained and both empty columns compact");
    }
}

CIRCUIT_TEST("four distinct fluid tick names round trip after the cell becomes stone") {
    for (auto id : versions) {
        auto c = snapshot(id);
        auto& level = c.state.level(target_key.dimension);
        const auto pos = level.ticks.front().tick.pos;
        level.ticks.clear();
        level.next_suborder = 0;
        level.blocks = {{pos, blocks::stone().raw()}};
        for (auto key : {fluid_ticks::water, fluid_ticks::flowing_water, fluid_ticks::lava, fluid_ticks::flowing_lava}) {
            const auto type = fluid_ticks::is_water(key) ? BlockType::water : BlockType::other;
            level.ticks.push_back({TickList::fluid, {pos, type, 54, -1, level.next_suborder++, key}});
        }
        auto detached = level;
        detached.next_suborder = 0;
        const auto column = encode_column(level, 55);
        require(column.at(11) == std::byte{123} && column.at(15) == std::byte{55} &&
                decode_column(column, target_key, 55) == detached, "detached fluid marker and four independent jobs");
        const auto bytes = storage::encode_checkpoint(c);
        require(bytes.at(11) == std::byte{123} && storage::decode_checkpoint(bytes) == c, "complete fluid snapshot");
        auto hidden = column;
        hidden.erase(hidden.begin() + 8, hidden.begin() + 12);
        require(!decode_column(hidden, target_key, 55), "a missing marker cannot hide precise jobs");
        const auto reject = [&](auto change) {
            auto copy = c;
            change(copy, copy.state.level(target_key.dimension).ticks);
            require(!saving_format(copy), "noncanonical fluid queue");
        };
        reject([](auto& copy, auto&) { copy.rules_id = player_rules; });
        reject([](auto& copy, auto&) { copy.state.entity_namespace.reset(); });
        reject([](auto&, auto& ticks) { ticks[1].tick.registry_target = fluid_ticks::water; });
        reject([](auto&, auto& ticks) { ticks[0].tick.registry_target = 0; });
        reject([](auto&, auto& ticks) { ticks[2].tick.registry_target = fluid_ticks::water; });
        reject([](auto&, auto& ticks) { ticks[3].tick.registry_target = UINT32_MAX; });
        reject([](auto&, auto& ticks) { ticks[3].list = TickList::block; });
    }
}
} // namespace
