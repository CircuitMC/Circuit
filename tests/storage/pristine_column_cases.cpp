// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/flat_columns.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <ranges>
#include <set>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
namespace protocol = circuit::protocol;
using namespace storage::detail;
using storage::Checkpoint;
using storage::FlatColumns;
using storage::WorldDirectory;
using protocol::Bytes;
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
constexpr auto ow = DimensionId::overworld;
constexpr auto nether = DimensionId::the_nether;
constexpr circuit::entity::Uuid ns{153, 612};
constexpr ChunkKey left{ow, {-1, 0}}, right{ow, {0, 0}};
const Path root = "/pristine";
const FlatColumns stone{0, {}};

Checkpoint initial(const char* id, const FlatColumns& profile, std::string_view rules = player_rules) {
    const auto& bundle = **BundleRegistry::select_for_replay(id, rules);
    Checkpoint c{id, std::string(rules), 7, {}, {{"test", Bytes{std::byte{19}}}}};
    if (persistent_rules(rules)) c.state.entity_namespace = ns;
    c.state.next_entity_id = 1;
    auto& level = c.state.level(ow);
    level.chunks.push_back({left.pos, 3, ChunkLevel::unloaded, 34, 34, 1, 0});
    level.chunks.push_back({right.pos, 4, ChunkLevel::border, 33, 34, 0, 0});
    level.last_active = 1;
    level.random_tick = 42;
    level.random = 13;
    c.state.time = 4;
    c.state.started = 3;
    std::vector<BlockState> rows;
    if (profile.floor_y) rows.push_back(blocks::stone());
    else if (!profile.layers.empty()) rows = expand_flat_layers(bundle, profile.layers).value();
    for (std::int32_t x = -16; x < 16; ++x) {
        auto y = profile.floor_y.value_or(bundle.world.min_y);
        for (auto row : rows) {
            if (!row.is_air())
                for (std::int32_t z = 0; z < 16; ++z) level.blocks.emplace_back(BlockPos{x, y, z}, row.raw());
            ++y;
        }
    }
    return c;
}

void same(const Checkpoint& actual, const Checkpoint& expected) {
    require(actual == expected && digest(actual.state) == digest(expected.state) &&
            storage::encode_checkpoint(actual) == storage::encode_checkpoint(expected), "complete canonical world and bits");
}

auto column_files(const MemoryFilesystem& disk) {
    return std::ranges::count_if(disk.list(root).value(), [](const auto& name) { return name.starts_with("col-"); });
}

storage::detail::Generation stage(MemoryFilesystem& disk, const Checkpoint& c, std::optional<FlatColumns> profile) {
    std::set<std::string> damaged;
    return stage_columns(disk, root, 1, c, {}, nullptr, damaged, profile).value();
}

void verify(const MemoryFilesystem& disk, const Checkpoint& c, const storage::detail::Generation& g, int version) {
    require(g.bytes.at(7) == std::byte(version), "generation layout");
    ColumnIndex external;
    std::set<std::string> damaged;
    bool unsupported{};
    const auto base = saving_format(c).value().base;
    const auto loaded = load_columns(disk, root, 1, g.bytes, base, external, unsupported, damaged);
    require(loaded.has_value(), loaded ? "load generation" : loaded.error());
    require(!unsupported && damaged.empty() && external == g.columns, "only physical files remain indexed");
    same(*loaded, c);
}

CIRCUIT_TEST("flat storage keeps the exact world and clocks without external files for matching terrain") {
    const FlatColumns layers{{}, {{"minecraft:bedrock", 1}, {"minecraft:air", 2}, {"minecraft:grass_block", 1}}};
    for (auto id : releases) {
        const auto v12 = (**BundleRegistry::select_for_simulation(id)).rules->id;
        for (auto rules : {v12, identity_rules, player_rules}) {
            for (const auto& profile : {FlatColumns{}, stone, FlatColumns{-64, {}}, FlatColumns{319, {}}, layers}) {
                auto c = initial(id, profile, rules);
                c.state.level(ow).chunks.back().resumes = c.state.time + reload_resume;
                c.state.level(ow).block_events.push_back({{-1, 8, 9}, BlockType::piston, 1, 4});
                c.state.level(ow).block_events.push_back({{0, 9, 3}, BlockType::piston, 0, 5});
                c.state.level(nether).sequences.emplace_back("minecraft:blocks/stone", RandomSequence{9, 5});
                MemoryFilesystem disk;
                const auto plain = stage(disk, c, {});
                verify(disk, c, plain, 1);
                require(plain.columns.size() == 2 && column_files(disk) == 2, "ordinary writer remains the default");
                MemoryFilesystem compact;
                const auto reduced = stage(compact, c, profile);
                verify(compact, c, reduced, 3);
                require(reduced.columns.empty() && !column_files(compact), "no column files for generated terrain");
                const auto full = stage(compact, c, {});
                require(full.columns == plain.columns && full.bytes == plain.bytes, "deactivation restores exact ordinary bytes");
            }
        }
    }
}

CIRCUIT_TEST("only complete flat matches without local work can omit their terrain files") {
    for (auto id : releases) {
        const auto check = [&](auto change) {
            auto c = initial(id, stone);
            change(c, c.state.level(ow));
            MemoryFilesystem disk;
            const auto g = stage(disk, c, stone);
            require(g.columns.size() == 1 && g.columns.contains(left) && column_files(disk) == 1, "modified owner remains physical");
            verify(disk, c, g, 3);
        };
        check([](auto&, auto& l) { l.blocks.erase(l.blocks.begin()); });
        check([](auto&, auto& l) { l.blocks.front().second = blocks::glass().raw(); });
        check([](auto&, auto& l) {
            l.blocks.front().second = blocks::hopper().raw();
            l.block_entities.emplace_back(l.blocks.front().first, BlockEntity{BlockType::hopper, l.next_block_entity_order++,
                                                                             std::vector<ItemStack>(5), -1});
        });
        check([](auto&, auto& l) {
            l.ticks.push_back({TickList::block, {{-1, 0, 1}, BlockType::stone, 77, 0, l.next_suborder++}});
        });
        check([](auto&, auto& l) { l.turn_offs.push_back({{-1, 3, 1}, 3}); });
        check([](auto& c, auto& l) {
            auto& e = l.entities.emplace_back();
            e.id = {c.state.next_entity_id++};
            e.uuid = {35, 31};
            e.position = {-0.5, 7, 0.5};
            e.item().stack = {items::stone, 1};
            e.item().rotation.pitch = -0.0f;
            e.returns = 10;
        });
        auto c = initial(id, stone);
        c.state.level(nether).chunks.push_back({{}, 1, ChunkLevel::unloaded, 34, 34});
        MemoryFilesystem disk;
        const auto mixed = stage(disk, c, stone);
        require(mixed.columns.size() == 1 && mixed.columns.contains({nether, {}}), "no other dimension is implicit");
        verify(disk, c, mixed, 3);
        const auto different = stage(disk, c, FlatColumns{1, {}});
        require(different.columns.size() == 3, "mismatched generator cannot erase imported terrain");
        verify(disk, c, different, 1);
    }
}

CIRCUIT_TEST("the flat predicate requires every distinct coordinate and a valid generator") {
    for (auto id : releases) {
        auto c = initial(id, stone);
        const auto profile = FlatRows::resolve(c, stone).value();
        auto duplicate = c;
        duplicate.state.levels.push_back(c.state.level(ow));
        require(!FlatRows::resolve(duplicate, stone), "duplicate dimension cannot split ownership");
        auto& level = c.state.level(ow);
        level.chunks.pop_back();
        level.blocks.resize(256);
        require(profile.matches(level, 1), "the whole row matches");
        require(profile.matches(level, std::size_t{1} << 17) &&
                !profile.matches(level, (std::size_t{1} << 17) + 1), "bounded reconstruction");
        const auto empty = FlatRows::resolve(c, FlatColumns{}).value();
        LevelDump void_level;
        void_level.dimension = ow;
        void_level.chunks = level.chunks;
        require(empty.matches(void_level, std::size_t{1} << 18) &&
                !empty.matches(void_level, (std::size_t{1} << 18) + 1), "bounded records");
        level.blocks.front() = level.blocks.at(1);
        require(!profile.matches(level, 1) && !profile.ordered(level), "a hole with a duplicate has the same count");
        std::set<std::string> damaged;
        MemoryFilesystem disk;
        require(!stage_columns(disk, root, 1, c, {}, nullptr, damaged, stone), "no conversion through the ordinary writer");
        level.blocks.front().first = {-16, 0, 0};
        require(profile.matches(level, 1), "first negative coordinate restored");
        auto& tick = level.ticks.emplace_back();
        tick.tick.pos = {-16, 0, 0};
        require(!profile.matches(level, 1), "pending work keeps its owner");
        level.ticks.clear();
        level.block_entities.emplace_back(BlockPos{-16, 0, 0}, BlockEntity{});
        require(!profile.matches(level, 1), "a block entity is not terrain");
        require(!FlatRows::resolve(c, FlatColumns{320, {}}) && !FlatRows::resolve(c, FlatColumns{-65, {}}) &&
                !FlatRows::resolve(c, FlatColumns{0, {{"minecraft:stone", 1}}}) &&
                !FlatRows::resolve(c, FlatColumns{{}, {{"minecraft:chest", 1}}}), "invalid template");
    }
}

CIRCUIT_TEST("flat recovery respects waiting entities, pending data and both sides of a seam") {
    for (auto id : releases) {
        auto c = initial(id, stone);
        auto& e = c.state.level(ow).entities.emplace_back();
        e.id = {c.state.next_entity_id++};
        e.uuid = {1, 65};
        e.position = {16.25, 2, 1};
        e.item().stack = {items::stone, 3};
        e.item().rotation.yaw = 123.5f;
        MemoryFilesystem legacy;
        const auto plain = stage(legacy, c, {});
        verify(legacy, c, plain, 2);
        MemoryFilesystem compact;
        const auto reduced = stage(compact, c, stone);
        verify(compact, c, reduced, 3);
        require(reduced.columns.empty(), "the waiting item is in the header");
        auto owns = c;
        owns.state.level(ow).entities.front().position.x = 15.75;
        const auto inside = stage(compact, owns, stone);
        require(inside.columns.size() == 1 && inside.columns.contains(right), "crossing into known terrain materializes its file");
        verify(compact, owns, inside, 3);
        e.position.x = 17.25;
        std::set<std::string> damaged;
        require(!stage_columns(compact, root, 1, c, {}, nullptr, damaged, stone), "too far to await first load");
    }
}

CIRCUIT_TEST("flat headers refuse corrupt profiles, duplicate ownership and hidden payloads") {
    for (auto id : releases) {
        MemoryFilesystem disk;
        auto full = initial(id, FlatColumns{});
        const auto plain = stage(disk, full, {});
        const auto synthetic = [&](const Checkpoint& c, std::span<const std::byte> profile, bool alias = false) {
            protocol::Writer w;
            w.raw(protocol::as_bytes("CIRCGEN")).u8(3).i64(1).prefixed_bytes(encode_header(c, {55})).raw(profile);
            w.varint(alias ? 1 : 0);
            if (alias) w.u8(static_cast<std::uint8_t>(ow)).i32(-1).i32(0).string(plain.columns.at(left), 64);
            return w.take();
        };
        const auto reject = [&](const Bytes& bytes) {
            bool unsupported{};
            ColumnIndex index;
            std::set<std::string> damaged;
            const auto got = load_columns(disk, root, 1, bytes, 55, index, unsupported, damaged);
            require(!got && unsupported && damaged.empty(), "a sealed bad profile cannot authorize an older generation");
        };
        const auto empty = protocol::Writer{}.u16(0).take();
        verify(disk, full, storage::detail::Generation{{}, synthetic(full, empty)}, 3);
        auto edges = full;
        edges.state.level(ow).chunks.front().pos = {-world_border / 16, world_border / 16 - 1};
        edges.state.level(ow).chunks.back().pos = {world_border / 16 - 1, -world_border / 16};
        verify(disk, edges, storage::detail::Generation{{}, synthetic(edges, empty)}, 3);
        const auto row = protocol::Writer{}.u16(1).i32(static_cast<std::int32_t>(blocks::stone().raw())).take();
        const auto floor = initial(id, FlatColumns{-64, {}});
        verify(disk, floor, storage::detail::Generation{{}, synthetic(full, row)}, 3);
        auto waiting = full;
        auto& drop = waiting.state.level(ow).entities.emplace_back();
        drop.id = {waiting.state.next_entity_id++};
        drop.uuid = {17, 27};
        drop.position = {16.25, 3, 0.5};
        drop.item().stack = {items::stone, 1};
        verify(disk, waiting, storage::detail::Generation{{}, synthetic(waiting, empty)}, 3);
        drop.position.x = 15.75;
        reject(synthetic(waiting, empty));
        reject(synthetic(full, empty, true));
        reject(synthetic(full, protocol::Writer{}.u16(1).i32(0).take()));
        reject(synthetic(full, protocol::Writer{}.u16(1).i32(-1).take()));
        reject(synthetic(full, protocol::Writer{}.u16(1).i32(static_cast<std::int32_t>(blocks::hopper().raw())).take()));
        for (auto name : {"sand", "wheat", "oak_leaves"}) {
            const auto key = registry::find_block((**BundleRegistry::select_for_simulation(id)).schema.content_release, name);
            const auto raw = BlockState::registered(registry::block(*key).default_state).raw();
            reject(synthetic(full, protocol::Writer{}.u16(1).i32(static_cast<std::int32_t>(raw)).take()));
        }
        reject(synthetic(full, protocol::Writer{}.u16(385).take()));
        reject(synthetic(full, protocol::Writer{}.u16(1).take()));
        auto trailing = synthetic(full, empty);
        trailing.push_back(std::byte{});
        reject(trailing);
        reject(synthetic(initial(id, stone), empty));
        auto bad = full;
        bad.state.level(ow).chunks.clear();
        reject(synthetic(bad, empty));
        bad = full;
        bad.state.level(ow).dimension = nether;
        reject(synthetic(bad, empty));
        bad = full;
        std::ranges::reverse(bad.state.level(ow).chunks);
        reject(synthetic(bad, empty));
        bad = full;
        bad.state.level(ow).chunks.front().pos = right.pos;
        reject(synthetic(bad, empty));
        bad = full;
        bad.state.level(ow).chunks.front().pos.x = -world_border / 16 - 1;
        reject(synthetic(bad, empty));
        bad = full;
        bad.state.level(ow).chunks.front().resumes = 1;
        reject(synthetic(bad, empty));
        bad = full;
        bad.state.level(ow).chunks.front().saved_at = full.state.time + 2;
        reject(synthetic(bad, empty));
        bad = full;
        bad.state.level(ow).chunks.back().saved_at = 1;
        reject(synthetic(bad, empty));
        bad = full;
        bad.state.level(ow).chunks.back().resumes = full.state.time + reload_resume + 1;
        reject(synthetic(bad, empty));
        bad = full;
        bad.state.level(ow).chunks.back().load = 32;
        reject(synthetic(bad, empty));
    }
}

CIRCUIT_TEST("flat preparation and policy changes retain both manifest generations and real changes") {
    for (auto id : releases) {
        auto c = initial(id, stone);
        MemoryFilesystem disk;
        WorldDirectory writer(disk, root, id, c.rules_id, ns);
        writer.checkpoint_columns(c).value();
        require(column_files(disk) == 2, "ordinary baseline");
        const auto save = [&](bool modified, std::optional<FlatColumns> profile) {
            writer.append({++c.state.time, {}}, true).value();
            const std::array one{left};
            writer.mark_dirty(c.state.time, modified ? std::span<const ChunkKey>(one) : std::span<const ChunkKey>{});
            writer.checkpoint_columns(c, nullptr, profile).value();
            auto copy = disk.crashed();
            const auto recovered = WorldDirectory(copy, root, id, c.rules_id, ns).recover().value().value();
            same(recovered.checkpoint, c);
            require(recovered.inputs.empty() && recovered.notes.empty(), "latest checkpoint authoritative");
        };
        save(false, stone);
        require(column_files(disk) == 2, "old full checkpoint still reachable");
        save(false, stone);
        require(!column_files(disk), "no external file after the last full reference retires");
        auto& cells = c.state.level(ow).blocks;
        const auto removed = cells.front();
        cells.erase(cells.begin());
        save(true, stone);
        require(column_files(disk) == 1, "the air edit stays deleted");
        cells.insert(cells.begin(), removed);
        save(true, stone);
        require(column_files(disk) == 1, "previous edit retained for fallback");
        save(false, stone);
        require(!column_files(disk), "restored terrain can be omitted");
        save(false, {});
        require(column_files(disk) == 2, "disabling restores every file without a gameplay edit");

        writer.append({++c.state.time, {}}, true).value();
        writer.mark_dirty(c.state.time, {});
        const auto before = disk.writes().size();
        writer.prepare_columns(c, stone).value();
        require(disk.writes().size() == before, "the hint also omits matching columns");
        cells.front().second = blocks::glass().raw();
        writer.append({++c.state.time, {}}, true).value();
        writer.mark_dirty(c.state.time, std::array{left});
        std::string warning;
        writer.checkpoint_columns(c, &warning, stone).value();
        require(warning.empty(), "a clean hint is not an authoritative snapshot");
        auto current = disk.crashed();
        same(WorldDirectory(current, root, id, c.rules_id, ns).recover().value().value().checkpoint, c);
        auto missing = disk.crashed();
        const auto last = "gen-00000000000000000012-0000000008.bin";
        auto* damaged = missing.bytes(root / last);
        require(damaged && damaged->at(7) == std::byte{3}, "latest compact generation");
        // A valid checksum cannot turn an unknown profile into
        // permission to roll back. Keep a readable previous generation.
        auto sealed = disk.crashed();
        auto* payload = sealed.bytes(root / last);
        auto* manifest = sealed.bytes(root / "manifest");
        require(payload && manifest, "both generation and manifest");
        const auto previous_hash = storage::sha256_hex(*payload);
        const auto slot = std::ranges::search(*manifest, protocol::as_bytes(previous_hash));
        require(!slot.empty(), "generation hash present");
        protocol::Reader index(*payload);
        (void)index.raw(16).value();
        (void)index.prefixed_bytes(payload->size()).value();
        const auto count = index.u16().value();
        require(count == 65, "stone floor ends at Y=0");
        const auto last_row = index.position_in_input() + 4 * (static_cast<std::size_t>(count) - 1);
        std::fill_n(payload->begin() + static_cast<std::ptrdiff_t>(last_row), 4, std::byte{});
        const auto updated = storage::sha256_hex(*payload);
        std::ranges::copy(protocol::as_bytes(updated), slot.begin());
        WorldDirectory locked(sealed, root, id, c.rules_id, ns);
        const auto rejected = locked.recover();
        require(!rejected && rejected.error().contains("unsupported flat terrain") &&
                !locked.append({13, {}}, true) && sealed.writes().empty(), "no fallback for sealed unsupported rows");

        damaged->back() ^= std::byte{1};
        const auto prior = WorldDirectory(missing, root, id, c.rules_id, ns).recover().value().value();
        require(prior.checkpoint.state.time == 10 && prior.inputs == std::vector<TickInput>{{11, {}}, {12, {}}} &&
                !prior.notes.empty(), "fallback to ordinary with both log inputs");
    }
}

CIRCUIT_TEST("crashes at the flat manifest switch preserve a valid generation and every durable input") {
    for (auto id : releases) for (bool compact_first : {false, true}) {
        const auto initial_policy = compact_first ? std::optional{stone} : std::nullopt;
        const auto final_policy = compact_first ? std::nullopt : std::optional{stone};
        const auto old = initial(id, stone);
        auto fresh = old;
        ++fresh.state.time;
        const TickInput input{fresh.state.time, {}};
        const auto attempt = [&](std::size_t fail) {
            MemoryFilesystem disk;
            WorldDirectory writer(disk, root, id, fresh.rules_id, ns);
            writer.checkpoint_columns(old, nullptr, initial_policy).value();
            writer.append(input, true).value();
            const auto start = disk.operations();
            if (fail != SIZE_MAX) disk.crash_at(start + fail);
            const auto result = writer.checkpoint_columns(fresh, nullptr, final_policy);
            const auto finish = disk.operations();
            for (bool visible : {false, true}) {
                auto power_cut = disk.crashed(nullptr, visible);
                const auto got = WorldDirectory(power_cut, root, id, fresh.rules_id, ns).recover().value().value();
                if (got.checkpoint.state.time == old.state.time) {
                    require(!result && got.inputs == std::vector{input}, "replay input from the old cut");
                    same(got.checkpoint, old);
                } else {
                    require(got.inputs.empty(), "new cut already includes the input");
                    same(got.checkpoint, fresh);
                }
            }
            if (fail == SIZE_MAX) require(result.has_value(), "uninterrupted publication");
            return finish - start;
        };
        const auto count = attempt(SIZE_MAX);
        for (std::size_t cut = 0; cut < count; ++cut) (void)attempt(cut);
    }
}

CIRCUIT_TEST("flat generations retain the first frozen prefix and subsequent closed frames") {
    for (auto id : releases) {
        const auto c = initial(id, stone);
        MemoryFilesystem disk;
        constexpr auto mode = storage::WalMode::prefixes;
        WorldDirectory writer(disk, root, id, c.rules_id, ns, mode);
        writer.checkpoint_columns(c).value();
        const TickInput prefix{5, {{1, SetDayTime{5}}}};
        writer.checkpoint_with_prefix(c, prefix, nullptr, stone).value();
        const auto check = [&] {
            auto copy = disk.crashed();
            const auto r = WorldDirectory(copy, root, id, c.rules_id, ns, mode).recover().value().value();
            same(r.checkpoint, c);
            require(r.inputs == std::vector{prefix}, "one recovered command group");
        };
        check();
        require(!writer.checkpoint_columns(c, nullptr, stone), "no rotation while the prefix remains open");
        writer.append({5, {}}, true).value();
        check();
    }
}

CIRCUIT_TEST("restoring flat terrain at each exploration step is independent of the approach direction") {
    const std::array directions{ChunkPos{1, 0}, ChunkPos{-1, 0}, ChunkPos{0, 1}, ChunkPos{0, -1},
                                ChunkPos{1, 1}, ChunkPos{1, -1}, ChunkPos{-1, 1}, ChunkPos{-1, -1}};
    for (auto id : releases) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        const auto wood = registry::find_block(bundle.schema.content_release, "oak_log").value();
        const auto foliage = registry::find_block(bundle.schema.content_release, "oak_leaves").value();
        const auto log = BlockState::registered(registry::block(wood).default_state);
        const std::array persistent{registry::Property{"persistent", "true"}};
        const auto leaves = BlockState::registered(registry::state_of(foliage, persistent).value());
        std::optional<decltype(LevelDump::blocks)> reference;
        for (auto heading : directions) {
            std::array order{ChunkPos{-1, -1}, ChunkPos{0, -1}, ChunkPos{0, 0}, ChunkPos{-1, 0}};
            std::ranges::sort(order, {}, [heading](ChunkPos p) {
                return std::pair{p.x * heading.x + p.z * heading.z, p.z * heading.x - p.x * heading.z};
            });
            circuit::runtime::EngineOptions options;
            options.overworld_floor_y = 0;
            auto engine = circuit::runtime::strict_engine_factory()(bundle, 11, options, nullptr);
            auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 11, options, nullptr);
            Checkpoint c{id, std::string(bundle.rules->id), 11, engine->dump(), {}};
            MemoryFilesystem disk;
            WorldDirectory writer(disk, root, id, c.rules_id);
            writer.checkpoint_columns(c, nullptr, stone).value();
            Admissions admit;
            const auto advance = [&](std::vector<CommandBody> batch) {
                const auto inputs = admit(std::move(batch));
                const auto tick = engine->time() + 1;
                writer.append({tick, inputs}, true).value();
                engine->advance(inputs);
                oracle->advance(inputs);
                c.state = engine->dump();
                require(c.state == oracle->dump() && engine->trace() == oracle->trace() &&
                        engine->persistence() == oracle->persistence() &&
                        of_kind(engine->trace(), TraceKind::command_rejected).empty(), "uninterrupted oracle and recovered engine");
                writer.mark_dirty(tick, engine->persistence().columns);
                writer.checkpoint_columns(c, nullptr, stone).value();
                auto copy = disk.crashed();
                const auto recovered = WorldDirectory(copy, root, id, c.rules_id).recover().value().value();
                same(recovered.checkpoint, c);
                engine = circuit::runtime::strict_engine_factory()(bundle, 11, options, &recovered.checkpoint.state);
            };
            // Border-only tickets isolate initial terrain from dynamic growth.
            advance({SetGameRule{"randomTickSpeed", 0}});
            for (const auto pos : order) {
                const auto number = static_cast<std::uint32_t>(4 + pos.x + 2 * pos.z);
                advance({AddTicket{number, pos, 0, TicketType::unknown, 33}});
                require(!column_files(disk), "each new unmodified column has no external file");
            }
            require(c.state.overworld().blocks.size() == 4 * 256, "exactly four complete floor rows");
            // Authored canopy across four owners. It is not native tree generation.
            advance({place({-1, 1, -1}, log), place({-1, 2, -1}, leaves), place({0, 2, -1}, leaves),
                     place({-1, 2, 0}, leaves), place({0, 2, 0}, leaves)});
            require(column_files(disk) == 4, "every changed owner became physical");
            advance({place({0, 2, 0}, blocks::air()), place({-1, 0, 0}, blocks::air())});
            advance({RemoveTicket{1}, RemoveTicket{2}, RemoveTicket{3}, RemoveTicket{4}});
            for (const auto pos : order | std::views::reverse) {
                const auto number = static_cast<std::uint32_t>(4 + pos.x + 2 * pos.z);
                advance({AddTicket{number, pos, 0, TicketType::unknown, 33}});
            }
            require(state_at(c.state, {-1, 1, -1}) == log && state_at(c.state, {0, 2, -1}) == leaves &&
                    state_at(c.state, {0, 2, 0}).is_air() && state_at(c.state, {-1, 0, 0}).is_air(),
                    "reloaded neighbors cannot resurrect edited cells");
            if (!reference) reference = c.state.overworld().blocks;
            else require(*reference == c.state.overworld().blocks, "same final blocks across exploration histories");
        }
    }
}

CIRCUIT_TEST("a closed directory recovers mixed flat terrain and retains the previous compact generation") {
    namespace fs = std::filesystem;
    for (auto id : releases) {
        auto name = (fs::temp_directory_path() / "circuit-pristine-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "create temporary directory");
        struct Cleanup {
            Path path;
            ~Cleanup() { std::error_code error; fs::remove_all(path, error); }
        } cleanup{name};
        storage::PosixFilesystem fsys;
        auto c = initial(id, stone);
        const auto before = c;
        const auto open = [&] { return WorldDirectory(fsys, cleanup.path, id, c.rules_id, ns); };
        {
            auto writer = open();
            writer.checkpoint_columns(c, nullptr, stone).value();
            writer.append({5, {}}, true).value();
            c.state.time = 5;
            writer.mark_dirty(5, {});
            writer.prepare_columns(c, stone).value();
            c.state.level(ow).blocks.front().second = blocks::obsidian().raw();
            writer.append({6, {}}, true).value();
            c.state.time = 6;
            writer.mark_dirty(6, std::array{left});
            writer.checkpoint_columns(c, nullptr, stone).value();
        }
        same(open().recover().value().value().checkpoint, c);
        const auto files = fsys.list(cleanup.path).value();
        const auto stored = std::ranges::find_if(files, [](const auto& n) { return n.starts_with("col-"); });
        require(stored != files.end(), "modified column was durable");
        fsys.write_file(cleanup.path / *stored, {}).value();
        const auto prior = open().recover().value().value();
        same(prior.checkpoint, before);
        require(prior.inputs == std::vector<TickInput>{{5, {}}, {6, {}}} && !prior.notes.empty(),
                "ordinary physical damage retains a compact fallback");
    }
}

CIRCUIT_TEST("empty secondary columns share only their clocks and never an overworld generator") {
    for (auto id : releases) {
        auto c = initial(id, stone, portal_rules);
        constexpr auto end = DimensionId::the_end;
        for (const auto dim : {nether, end}) {
            auto& layer = c.state.level(dim);
            layer.chunks.push_back({left.pos, 12, ChunkLevel::unloaded, 34, 34, 2});
            layer.chunks.push_back({right.pos, 1, ChunkLevel::border, 33, 33});
        }
        MemoryFilesystem disk;
        const auto packed = stage(disk, c, stone);
        require(packed.columns.empty() && !column_files(disk), "two flat, four empty and no files");
        verify(disk, c, packed, 12);
        const auto ordinary = stage(disk, c, {});
        require(ordinary.columns.size() == 6, "the option is reversible");
        verify(disk, c, ordinary, 1);

        const auto check = [&](auto change) {
            auto edited = c;
            change(edited, edited.state.level(nether));
            MemoryFilesystem changed;
            const auto saved = stage(changed, edited, stone);
            require(saved.columns.size() == 1 && saved.columns.contains({nether, left.pos}),
                    "the one changed column has sole ownership");
            verify(changed, edited, saved, 12);
        };
        check([](auto&, auto& layer) { layer.blocks.emplace_back(BlockPos{-1, 7, 2}, blocks::glass().raw()); });
        check([](auto&, auto& layer) {
            layer.chunks.front().biomes = ColumnBiomes::create(nether, {"minecraft:crimson_forest"}, {}).value();
        });
        check([](auto&, auto& layer) {
            layer.ticks.push_back({TickList::block, {{-1, 3, 1}, BlockType::stone, 77, 0, layer.next_suborder++}});
        });
        check([](auto&, auto& layer) { layer.turn_offs.push_back({{-1, 4, 2}, 3}); });
        check([](auto& world, auto& layer) {
            auto& e = layer.entities.emplace_back();
            e.id = {world.state.next_entity_id++};
            e.uuid = {35, 31};
            e.position = {-0.5, 2, 1};
            e.item().stack = {items::stone, 3};
            e.returns = 10;
        });

        auto& surface = c.state.level(ow);
        surface.blocks.clear();
        surface.chunks.clear();
        const auto only = stage(disk, c, stone);
        require(only.columns.empty(), "no row table is needed without a surface");
        verify(disk, c, only, 12);
        auto many = c;
        for (int i = 1; i <= 128; ++i)
            many.state.level(end).chunks.push_back({{i, -33}, 4, ChunkLevel::unloaded, 34, 34, 1});
        const auto group = stage(disk, many, stone);
        require(group.columns.empty(), "multi-byte counts need no external table entries");
        verify(disk, many, group, 12);
        auto& e = c.state.level(nether).entities.emplace_back();
        e.id = {c.state.next_entity_id++};
        e.uuid = {1, 65};
        e.position = {16.25, 2, 1};
        e.item().stack = {items::stone, 3};
        const auto waiting = stage(disk, c, stone);
        require(waiting.columns.empty(), "a neighbor awaiting first load stays in the header");
        verify(disk, c, waiting, 12);
    }
}

CIRCUIT_TEST("empty secondary columns reject hidden payloads, invalid profiles and duplicate owners") {
    for (auto id : releases) {
        auto pristine = initial(id, FlatColumns{}, portal_rules);
        pristine.state.level(ow).chunks.clear();
        pristine.state.level(nether).chunks.push_back({left.pos, 4, ChunkLevel::unloaded, 34, 34, 1});
        MemoryFilesystem disk;
        const auto full = stage(disk, pristine, {});
        const auto make = [&](const Checkpoint& c, unsigned kind, int count, bool alias = false) {
            protocol::Writer w;
            w.raw(protocol::as_bytes("CIRCGEN")).u8(12).i64(1).prefixed_bytes(encode_header(c, {55}));
            w.u8(static_cast<std::uint8_t>(kind)).varint(count).varint(alias ? 1 : 0);
            if (alias) w.u8(static_cast<std::uint8_t>(nether)).i32(-1).i32(0).string(full.columns.at({nether, left.pos}), 64);
            return w.take();
        };
        const auto reject = [&](const Bytes& bytes) {
            ColumnIndex index;
            bool unsupported{};
            std::set<std::string> damaged;
            require(!load_columns(disk, root, 1, bytes, 55, index, unsupported, damaged) && unsupported && damaged.empty(),
                    "a sealed invalid empty profile cannot reopen an older generation");
        };
        const auto valid = make(pristine, 1, 1);
        const auto packed = stage(disk, pristine, stone);
        require(valid == packed.bytes, "canonical wrapper for a single empty column");
        verify(disk, pristine, packed, 12);
        for (auto kind : {0, 2, 12, 13, 255}) reject(make(pristine, kind, 1));
        for (auto count : {0, 2, 262145}) reject(make(pristine, 1, count));
        reject(make(pristine, 1, 1, true));
        auto old = pristine;
        old.rules_id = player_rules;
        reject(make(old, 1, 1));
        auto hidden = pristine;
        hidden.state.level(nether).blocks.emplace_back(BlockPos{-1, 1, 1}, blocks::glass().raw());
        reject(make(hidden, 1, 1));
        auto clock = pristine;
        clock.state.level(nether).chunks.front().saved_at = 12;
        reject(make(clock, 1, 1));
        auto surface = pristine;
        surface.state.level(nether).chunks.clear();
        surface.state.level(ow).chunks.push_back({left.pos, 4, ChunkLevel::unloaded, 34, 34, 1});
        reject(make(surface, 1, 1));
        for (std::size_t tail : {1, 2, 3}) reject(Bytes(valid.begin(), valid.end() - tail));
    }
}

CIRCUIT_TEST("compact residents keep identity and ownership across waiting, crossing, mining and reversal") {
    for (auto id : releases) {
        auto c = initial(id, stone, portal_rules);
        auto& level = c.state.level(ow);
        const auto drop = [&](double x, std::uint8_t count) {
            auto& item = level.entities.emplace_back();
            item.id = {c.state.next_entity_id++};
            item.uuid = {19, item.id.value};
            item.position = {x, 2, 1};
            item.item().stack = {items::stone, count};
            item.item().rotation.yaw = 123.5f;
            item.returns = x < 16 ? 10 : 0;
        };
        drop(15.75, 3);
        drop(16.25, 2);
        drop(-0.5, 1);
        MemoryFilesystem disk;
        const auto first = stage(disk, c, stone);
        require(first.columns.empty() && !column_files(disk), "one waiting actor and two residents, no terrain files");
        verify(disk, c, first, 14);
        const auto full = stage(disk, c, {});
        require(full.columns.size() == 2, "disabling omission restores separate columns");
        verify(disk, c, full, 2);

        auto moved = c;
        moved.state.level(ow).entities.front().position.x = -.25;
        const auto after = stage(disk, moved, stone);
        require(after.columns.empty() && after.bytes != first.bytes, "a transfer changes the header only");
        verify(disk, moved, after, 14);

        const auto original = level.blocks.front();
        level.blocks.erase(level.blocks.begin());
        const auto mined = stage(disk, c, stone);
        require(mined.columns.size() == 1 && mined.columns.contains(left), "the edited column owns its resident");
        verify(disk, c, mined, 14);
        level.blocks.insert(level.blocks.begin(), original);
        std::set<std::string> damaged;
        const std::set<ChunkKey> dirty{left};
        const auto back = stage_columns(disk, root, 1, c, mined.columns, &dirty, damaged, stone).value();
        require(back.columns.empty() && back.bytes == first.bytes, "a reverted edit needs no terrain file");
        verify(disk, c, back, 14);
        c.state.level(nether).chunks.push_back({right.pos, 3, ChunkLevel::unloaded, 34, 34, 1});
        const auto wrapped = stage(disk, c, stone);
        require(wrapped.columns.empty(), "resident and empty secondary records compose");
        verify(disk, c, wrapped, 14);
    }
}

CIRCUIT_TEST("compact residents require a matching header count, profile, rule set and regenerated owner") {
    for (auto id : releases) {
        auto c = initial(id, FlatColumns{}, portal_rules);
        auto& e = c.state.level(ow).entities.emplace_back();
        e.id = {c.state.next_entity_id++};
        e.uuid = {13, 91};
        e.position = {0.5, 2, 1};
        e.item().stack = {items::stone, 1};
        MemoryFilesystem disk;
        const auto saved = stage(disk, c, FlatColumns{});
        const auto bytes = [&](const Checkpoint& h, int version, int count) {
            protocol::Writer w;
            w.raw(protocol::as_bytes("CIRCGEN")).u8(14).i64(1).prefixed_bytes(encode_header(h, {55}));
            w.u8(static_cast<std::uint8_t>(version)).varint(count).u16(0).varint(0);
            return w.take();
        };
        const auto valid = bytes(c, 3, 1);
        require(valid == saved.bytes && saved.columns.empty(), "the resident wrapper has one canonical layout");
        verify(disk, c, saved, 14);
        const auto reject = [&](const Bytes& data) {
            ColumnIndex external;
            bool unsupported{};
            std::set<std::string> damaged;
            require(!load_columns(disk, root, 1, data, 55, external, unsupported, damaged) &&
                    unsupported && damaged.empty(), "never fall back past invalid resident ownership");
        };
        for (int inner : {0, 1, 2, 12, 14, 255}) reject(bytes(c, inner, 1));
        for (int count : {0, 2, 262145}) reject(bytes(c, 3, count));
        auto waiting = c;
        waiting.state.level(ow).entities.front().position.x = 16.25;
        reject(bytes(waiting, 3, 1));
        auto legacy = c;
        legacy.rules_id = player_rules;
        reject(bytes(legacy, 3, 1));
        for (std::size_t n = 1; n <= 6; ++n) reject(Bytes(valid.begin(), valid.end() - n));
    }
}
} // namespace
