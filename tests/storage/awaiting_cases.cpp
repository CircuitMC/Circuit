// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>
#include <ranges>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
namespace storage = circuit::storage;
namespace protocol = circuit::protocol;
using storage::Checkpoint;
using storage::WorldDirectory;
using storage::detail::ColumnIndex;
using Bytes = protocol::Bytes;
constexpr auto ow = DimensionId::overworld;
constexpr auto nether = DimensionId::the_nether;
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};
const Path root = "/waiting";

CIRCUIT_TEST("column generations keep new drops awaiting first load and transfer them once to the destination") {
    for (const auto* version : versions) {
        const auto& b = **BundleRegistry::select_for_simulation(version);
        const auto gourd = registry::find_block(b.schema.content_release, "pumpkin");
        const auto pumpkin = BlockState::registered(registry::state_of(*gourd, {}).value());
        const std::string rules(b.rules->id);
        auto engine = runtime::strict_engine_factory()(b, 7, {}, nullptr);
        auto reference = circuit::oracle::oracle_engine_factory()(b, 7, {}, nullptr);
        Admissions admit;
        MemoryFilesystem fs;
        WorldDirectory dir(fs, root, version, rules);
        constexpr ChunkKey target{ow, {-1, 0}};
        constexpr BlockPos pos{0, 2, 1};
        constexpr PlayerKey key{4, 2};
        const auto step = [&](std::vector<CommandBody> batch, int format) {
            const auto commands = admit(std::move(batch));
            const auto tick = engine->time() + 1;
            dir.append({tick, commands}, true).value();
            engine->advance(commands);
            reference->advance(commands);
            const auto state = engine->dump();
            require(state == reference->dump() && engine->trace() == reference->trace() &&
                    engine->persistence() == reference->persistence(), "uninterrupted oracle and restored engine agree");
            dir.mark_dirty(tick, engine->persistence().columns);
            dir.checkpoint_columns({version, rules, 7, state, {}}).value();
            auto copy = fs.crashed();
            const auto gen = std::ranges::max(copy.list(root).value() | std::views::filter(
                [](const auto& name) { return name.starts_with("gen-"); }));
            require(copy.bytes(root / gen)->at(7) == std::byte(format), "generation version follows pending ownership");
            const auto saved = WorldDirectory(copy, root, version, rules).recover().value().value();
            require(saved.notes.empty() && saved.inputs.empty() && saved.checkpoint.state == state, "exact durable state");
            engine = runtime::strict_engine_factory()(b, 7, {}, &saved.checkpoint.state);
            require(engine->dump() == state, "restored snapshot");
        };
        dir.checkpoint({version, rules, 7, engine->dump(), {}}).value();
        step({AddTicket{1, {}, 0, TicketType::unknown, 33}}, 1);
        step({SetPlayerSlot{key, 36, {items::shears, 1}}, place(pos, pumpkin),
              PlayerUse{key, 36, pos, Direction::west, Direction::west, Direction::west, false, true, 3, 3}}, 2);
        const auto pending = engine->dump();
        require(pending.overworld().chunks.size() == 1 && pending.overworld().entities.size() == 1 &&
                pending.overworld().entities.front().position.x < 0 && !engine->column(target) && !engine->entity(ow, {1}),
                "negative fractional position, no destination created");
        const auto written = fs.writes().size();
        step({}, 2);
        require(std::ranges::none_of(fs.writes() | std::views::drop(written),
                [](const auto& name) { return name.starts_with("col-"); }), "clean columns are reused");
        step({RemoveTicket{1}}, 2);
        step({AddTicket{2, target.pos, 0, TicketType::unknown, 33}}, 1);
        const auto attached = engine->column(target);
        require(engine->entity(ow, {1}) && attached && attached->entities.size() == 1, "first load attaches the drop");
        step({RemoveTicket{2}}, 1);
        require(!engine->entity(ow, {1}) && engine->dump().overworld().chunks.size() == 2,
                "an unloaded destination still owns its entities");
    }
}

CIRCUIT_TEST("column generations validate awaiting ownership and reject forged or unsupported headers") {
    using namespace storage::detail;
    const auto& bundle = **BundleRegistry::select_for_simulation("java-1.21.8");
    Checkpoint c{std::string(bundle.id), std::string(bundle.rules->id), 7, {}, {}};
    c.state.next_entity_id = 3;
    auto& level = c.state.level(ow);
    level.chunks.push_back({{}, 1, ChunkLevel::border, 33, 33});
    Entity resident;
    resident.id = {1};
    resident.position = {15.5, 2, 3};
    resident.item().stack = {items::stone, 1};
    level.entities.push_back(resident);
    Entity waiting = resident;
    waiting.id = {2};
    waiting.position.x = 16.15;
    MemoryFilesystem fs;
    std::set<std::string> damaged;
    const auto save = [&](const Checkpoint& input) { return stage_columns(fs, root, 1, input, {}, nullptr, damaged); };
    const auto ordinary = save(c).value();
    Checkpoint empty = c;
    empty.state.level(ow).chunks.clear();
    empty.state.level(ow).entities.clear();
    const auto generation = [&](const Checkpoint& header, std::uint8_t version) {
        protocol::Writer w;
        w.raw(protocol::as_bytes("CIRCGEN")).u8(version).i64(1).prefixed_bytes(storage::encode_checkpoint(header));
        w.varint(1).u8(static_cast<std::uint8_t>(ow)).i32(0).i32(0).string(ordinary.columns.at({ow, {}}), 64);
        return w.take();
    };
    bool unsupported{};
    const auto read = [&](const Bytes& bytes) {
        unsupported = false;
        ColumnIndex index;
        return load_columns(fs, root, 1, bytes, 53, index, unsupported, damaged);
    };
    require(generation(empty, 1) == ordinary.bytes && read(ordinary.bytes).value() == c, "original generation bytes");
    require(!read(generation(empty, 2)) && !unsupported, "new generation needs a pending entity");
    require(!read(generation(empty, 3)) && unsupported, "flat layout requires an explicit template and at least one column");
    require(!read(generation(empty, 4)) && unsupported, "a platform generation requires an explicit template");
    require(!read(generation(empty, 5)) && unsupported, "a decorated generation needs a nonempty valid tree");
    require(!read(generation(empty, 6)) && unsupported, "a variable grove requires a sealed descriptor");
    require(!read(generation(empty, 7)) && unsupported, "unknown generations cannot fall back silently");
    auto header = empty;
    header.state.level(ow).entities.push_back(waiting);
    require(!read(generation(header, 1)) && !unsupported, "no column payloads in old headers");
    auto good = c;
    good.state.level(ow).entities.push_back(waiting);
    const auto encoded = save(good).value();
    require(generation(header, 2) == encoded.bytes && encoded.columns == ordinary.columns &&
            read(encoded.bytes).value() == good, "only the generation header changes");
    const auto reject = [&](auto alter) {
        auto bad = header;
        alter(bad.state.level(ow).entities.front());
        auto input = c;
        input.state.level(ow).entities.push_back(bad.state.level(ow).entities.front());
        require(!save(input) && !read(generation(bad, 2)) && !unsupported, "invalid pending entity on write and read");
    };
    reject([](Entity& e) { ++e.tick_count; });
    reject([](Entity& e) { e.returns = 1; });
    reject([](Entity& e) { e.position.x = 17; });
    reject([](Entity& e) { e.position.z = 16; });
    reject([](Entity& e) { e.position.x = world_border; });
    reject([](Entity& e) { e.position.y = 5000; });
    reject([](Entity& e) { e.piston_tick = 1; });
    reject([](Entity& e) { e.fall_distance = -1; });
    reject([](Entity& e) { e.item().stack = {}; });
    reject([](Entity& e) { e.id = {}; });
    reject([](Entity& e) { e.id = {3}; });
    reject([](Entity& e) { e.id = {1}; });
    auto misplaced = header;
    misplaced.state.level(ow).entities.front().position.x = 15.5;
    require(!read(generation(misplaced, 2)), "existing destination must own the entity");
    auto duplicate = header;
    duplicate.state.level(ow).entities.push_back(waiting);
    require(!read(generation(duplicate, 2)), "duplicate header id");
    auto other = empty;
    other.state.level(nether).entities.push_back(waiting);
    auto orphan = c;
    orphan.state.level(nether).entities.push_back(waiting);
    require(!save(orphan) && !read(generation(other, 2)), "adjacent column in another dimension");
    auto removed = good;
    removed.state.level(ow).chunks.clear();
    removed.state.level(ow).entities = {waiting};
    require(!stage_columns(fs, root, 2, removed, ordinary.columns, nullptr, damaged),
            "removed columns in a previous generation do not establish adjacency");
    header.state.level(ow).turn_offs.emplace_back(BlockPos{16, 3, 0}, 0);
    require(!read(generation(header, 2)), "new header does not accept torch records");
    auto truncated = encoded.bytes;
    truncated.pop_back();
    require(!read(truncated) && !unsupported, "truncated generation is corruption");
}
} // namespace
