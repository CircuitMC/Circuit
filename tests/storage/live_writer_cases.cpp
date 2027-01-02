// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/live_writer.hpp>
#include <chrono>
#include <semaphore>
#include <thread>

namespace {
using namespace circuit::test;
using namespace std::chrono_literals;
namespace storage = circuit::storage;
using storage::Checkpoint;
using storage::LiveWriter;
using storage::WorldDirectory;
constexpr auto versions = std::array{"java-1.21.4", "java-1.21.8"};
constexpr circuit::entity::Uuid space{61, 59};
const Path root("/writer");
const std::string rules(player_rules);

struct Gate {
    std::binary_semaphore entered{0}, release{0};
    void stop() {
        entered.release();
        if (!release.try_acquire_for(15s)) throw std::runtime_error("blocked writer did not resume");
    }
    void wait() { require(entered.try_acquire_for(15s), "reached the injection point"); }
};

// The simulation uses the in-memory disk only while the publisher is parked.
// The last pause is exactly between manifest rename and directory sync.
struct Disk : MemoryFilesystem {
    Gate copying, switching;
    bool pause{}, renamed{}, fail_copy{};
    std::thread::id owner = std::this_thread::get_id();
    std::size_t syncs{};
    Status rename(const Path& from, const Path& to) override {
        auto ok = MemoryFilesystem::rename(from, to);
        if (ok && pause && to.filename() == "manifest") renamed = true;
        return ok;
    }
    Status sync_directory(const Path& dir) override {
        if (std::exchange(renamed, false)) switching.stop();
        return MemoryFilesystem::sync_directory(dir);
    }
    Status append(const Path& p, std::span<const std::byte> data, bool sync) override {
        if (sync) ++syncs;
        if (pause && p == successor) {
            pause = false;
            copying.stop();
            pause = true;
            if (fail_copy) fail_sync_once(operations() + 1);
            successor.clear();
        }
        return MemoryFilesystem::append(p, data, sync);
    }
    Path successor;
};

Checkpoint state(const char* id, Tick tick) {
    Checkpoint c{id, rules, 7, {}, {}};
    c.state.time = tick;
    c.state.entity_namespace = space;
    c.state.next_entity_id = 1;
    return c;
}

TickInput input(Tick tick) { return {tick, {{tick * 10, SetDayTime{static_cast<std::int64_t>(tick)}}}}; }

WorldDirectory open_world(storage::Filesystem& disk, const char* id) {
    return {disk, root, id, rules, space, storage::WalMode::prefixes};
}

void expect(MemoryFilesystem image, const char* id, Tick base, Tick end, bool fallback = false) {
    auto reader = open_world(image, id);
    auto r = reader.recover({}, 2, {}, fallback ? "refuse current" : "");
    require(r && *r, r ? "world exists" : r.error());
    require((**r).checkpoint.state.time == base && reader.last_tick() == end,
            std::format("expected {} through {}, got {} through {}", base, end, (**r).checkpoint.state.time, reader.last_tick()));
    Tick next = base;
    for (const auto& in : (**r).inputs) require(in == input(++next), "one copy of each admission");
    require(next == end, "no hole");
}

CIRCUIT_TEST("a live save keeps both logs complete through catch-up, manifest rename and a new prefix") {
    for (auto id : versions) for (bool framed : {false, true}) {
        Disk disk;
        auto dir = open_world(disk, id);
        dir.checkpoint_columns(state(id, 0)).value();
        LiveWriter writer(dir);
        if (framed) {
            writer.activate([&] { return state(id, 0); }, input(1), {}).status.value();
            writer.append({1, {}}, true).value();
        } else writer.append(input(1), false).value();
        writer.append(input(2), true).value();
        Gate staging;
        disk.pause = true;
        disk.successor = root / storage::segment_name(2, framed ? 3 : 2);
        writer.start([&] {
            require(std::this_thread::get_id() != disk.owner, "unpack on the writer");
            staging.stop();
            return state(id, 2);
        }).value();
        staging.wait();
        require(!writer.start({}) && !writer.prepare({}) && !writer.poll(1ms), "busy, no second snapshot or early write");
        writer.append(input(3), false).value();
        writer.append(input(4), true).value();
        expect(disk.crashed(), id, 0, 4);
        staging.release.release();
        disk.copying.wait();
        writer.append(input(5), false).value();
        writer.append(input(6), true).value();
        expect(disk.crashed(), id, 0, 6);
        disk.copying.release.release();
        disk.switching.wait();
        writer.append(input(7), false).value();
        writer.append(input(8), true).value();
        if (framed) writer.append(input(9), true, true).value();
        const auto end = framed ? 9 : 8;
        expect(disk.crashed(), id, 0, end);
        expect(disk.crashed(nullptr, true), id, 2, end);
        expect(disk.crashed(nullptr, true), id, 0, end, true);
        require(!writer.poll(1ms), "rename is not durable success");
        disk.switching.release.release();
        const auto saved = writer.poll(15s);
        require(saved && saved->status, "publication succeeded");
        if (framed) writer.append({9, {}}, true).value();
        else writer.append(input(9), false).value();
        writer.append(input(10), true).value();
        expect(disk.crashed(), id, 2, 10);
        expect(disk.crashed(), id, 0, 10, true);
    }
}

CIRCUIT_TEST("a live save and fallback replay to the same oracle bytes after later ticks") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        const std::string rule(bundle.rules->id);
        MemoryFilesystem disk, synchronous;
        WorldDirectory dir(disk, root, id, rule);
        WorldDirectory reference(synchronous, root, id, rule);
        auto engine = circuit::runtime::strict_engine_factory()(bundle, 7, {}, nullptr);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, nullptr);
        dir.checkpoint_columns({id, rule, 7, engine->dump(), {}}).value();
        reference.checkpoint_columns({id, rule, 7, engine->dump(), {}}).value();
        LiveWriter writer(dir);
        Admissions admit;
        const auto advance = [&](CommandBody command) {
            TickInput in{engine->time() + 1, admit({std::move(command)})};
            writer.append(in, true).value();
            reference.append(in, true).value();
            engine->advance(in.commands);
            oracle->advance(in.commands);
            writer.mark_dirty(in.tick, engine->persistence().columns);
            reference.mark_dirty(in.tick, engine->persistence().columns);
        };
        advance(ticket(1, {}, 0));
        advance(place({1, 1, 1}, blocks::stone()));
        reference.checkpoint_columns({id, rule, 7, engine->dump(), {}}).value();
        Gate gate;
        writer.start([&, snapshot = circuit::runtime::snapshot(*engine)]() mutable {
            gate.stop();
            return Checkpoint{id, rule, 7, snapshot(), {}};
        }).value();
        gate.wait();
        advance(place({1, 1, 1}, blocks::air()));
        advance(place({2, 1, 1}, blocks::hopper()));
        gate.release.release();
        writer.poll(15s).value().status.value();
        advance(place({3, 1, 1}, blocks::redstone_block()));
        // Only the predecessor is longer during a live rotation. The new
        // generation, manifest, columns and rebased WAL must match exactly.
        const auto names = synchronous.list(root).value();
        require(disk.list(root).value() == names, "same files as a synchronous checkpoint");
        for (const auto& name : names) {
            if (name == storage::segment_name(0, 1)) continue;
            require(disk.read_file(root / name).value() == synchronous.read_file(root / name).value(),
                    "synchronous bytes for " + name);
        }
        const auto encode = [&](WorldDump dump) { return storage::encode_checkpoint({id, rule, 7, std::move(dump), {}}); };
        const auto expected = encode(oracle->dump());
        require(encode(engine->dump()) == expected, "live bytes");
        for (bool fallback : {false, true}) {
            auto image = disk.crashed();
            WorldDirectory reader(image, root, id, rule);
            const auto r = reader.recover({}, 1, {}, fallback ? "refused" : "").value().value();
            require(r.checkpoint.state.time == (fallback ? 0u : 2u), "correct generation");
            auto replay = circuit::runtime::strict_engine_factory()(bundle, 7, {}, &r.checkpoint.state);
            for (const auto& in : r.inputs) replay->advance(in.commands);
            require(encode(replay->dump()) == expected, "replayed bytes");
        }
    }
}

// Counts what a save asks for, and refuses a second column beside the first.
struct Asked : circuit::gameplay::ColumnBlocks {
    std::shared_ptr<const circuit::gameplay::ColumnBlocks> blocks;
    std::vector<ChunkPos>* columns;
    Asked(std::shared_ptr<const circuit::gameplay::ColumnBlocks> blocks, std::vector<ChunkPos>* columns)
        : blocks(std::move(blocks)), columns(columns) {}
    void append(ChunkPos pos, std::vector<std::pair<BlockPos, std::uint32_t>>& out) const override {
        require(out.empty(), "a column of its own");
        blocks->append(pos, out);
        columns->push_back(pos);
    }
};

CIRCUIT_TEST("a save unpacks only changed columns, one at a time, into the files of a complete state") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        const std::string rule(bundle.rules->id);
        MemoryFilesystem complete, packed;
        WorldDirectory a(complete, root, id, rule), b(packed, root, id, rule);
        auto engine = circuit::runtime::strict_engine_factory()(bundle, 7, {}, nullptr);
        Admissions admit;
        std::vector<ChunkPos> columns;
        const auto save = [&] {
            columns.clear();
            a.checkpoint_columns({id, rule, 7, engine->dump(), {}}).value();
            auto taken = circuit::runtime::packed_snapshot(*engine);
            Checkpoint c{id, rule, 7, taken.state(), {}, {}};
            for (const auto& level : c.state.levels) require(level.blocks.empty(), "no blocks in the state");
            for (std::size_t i = 0; i < c.packed.size(); ++i)
                if (taken.blocks[i]) c.packed[i] = std::make_shared<const Asked>(std::move(taken.blocks[i]), &columns);
            b.checkpoint_columns(std::move(c)).value();
            const auto names = complete.list(root).value();
            require(packed.list(root).value() == names, "the same files");
            for (const auto& name : names)
                require(complete.read_file(root / name).value() == packed.read_file(root / name).value(), "the bytes of " + name);
        };
        save();
        const auto advance = [&](std::vector<CommandBody> commands) {
            TickInput in{engine->time() + 1, admit(std::move(commands))};
            a.append(in, true).value();
            b.append(in, true).value();
            engine->advance(in.commands);
            a.mark_dirty(in.tick, engine->persistence().columns);
            b.mark_dirty(in.tick, engine->persistence().columns);
        };
        advance({ticket(1, {}, 2)});
        advance({place({-1, 1, -1}, blocks::stone()), place({-16, 40, -3}, blocks::glass()), place({0, 0, 0}, blocks::stone()),
                 place({15, 255, 15}, blocks::stone()), place({17, 7, 3}, blocks::redstone_block()), place({17, 7, -3}, blocks::hopper())});
        save();
        require(columns.size() == engine->dump().overworld().chunks.size() && columns.size() > 4, "every new column");
        advance({place({17, 8, 3}, blocks::stone())});
        save();
        // The hopper that has just been placed changes its column as well.
        require(columns == std::vector{ChunkPos{1, -1}, ChunkPos{1, 0}}, "only the changed columns");
        // What was saved opens again.
        auto disk = packed.crashed();
        WorldDirectory reader(disk, root, id, rule);
        const auto r = reader.recover().value().value();
        require(r.checkpoint.state.overworld().blocks == engine->dump().overworld().blocks, "the blocks of the world");
        // A single file needs them all.
        auto taken = circuit::runtime::packed_snapshot(*engine);
        MemoryFilesystem single;
        WorldDirectory other(single, root, id, rule);
        require(!other.checkpoint({id, rule, 7, taken.state(), {}, std::move(taken.blocks)}), "refused instead of lost");
    }
}

struct Listed : circuit::gameplay::ColumnBlocks {
    std::vector<std::pair<BlockPos, std::uint32_t>> blocks;
    void append(ChunkPos pos, std::vector<std::pair<BlockPos, std::uint32_t>>& out) const override {
        for (const auto& block : blocks) if (chunk_of(block.first) == pos) out.push_back(block);
    }
};

CIRCUIT_TEST("a save of packed blocks finds the block under every sealed chest, spawner and waiting hopper") {
    using namespace circuit::gameplay;
    for (const auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto cage = BlockState::registered(registry::block(registry::find_block(bundle.schema.content_release, "spawner").value()).default_state);
        auto c = state(id, 0);
        c.rules_id = portal_rules;
        const auto open = [&](storage::Filesystem& disk) { return WorldDirectory{disk, root, std::string(id), std::string(portal_rules), space, storage::WalMode::prefixes}; };
        auto& level = c.state.level(DimensionId::overworld);
        level.chunks.clear();
        const auto add = [&](BlockPos at, BlockState block) -> BlockEntity& {
            level.chunks.push_back({chunk_of(at), 1, ChunkLevel::unloaded, 34, 34});
            level.blocks.emplace_back(at, block.raw());
            auto& be = level.block_entities.emplace_back(at, BlockEntity{}).second;
            be.kind = block == cage ? BlockType::other : block.type();
            be.order = level.next_block_entity_order++;
            if (block != cage) be.slots.resize(container_size(be.kind));
            return be;
        };
        add({2, 30, 2}, blocks::chest()).loot = {DeferredLoot::Table::named, -17, "lab:chests/treasure"};
        add({18, 31, 2}, cage).spawner = PassiveSpawner{AnimalSpecies::cow, 1, 200, 200, 4, 6, 16, 4};
        add({34, 32, 2}, blocks::hopper()).cooldown = -1;

        MemoryFilesystem complete;
        auto whole = open(complete);
        whole.checkpoint_columns(c).value();
        for (std::size_t missing = 0; missing <= level.blocks.size(); ++missing) {
            auto listed = std::make_shared<Listed>();
            auto cut = c;
            listed->blocks = std::move(cut.state.level(DimensionId::overworld).blocks);
            cut.state.level(DimensionId::overworld).blocks.clear();
            const bool all = missing == listed->blocks.size();
            if (!all) listed->blocks.erase(listed->blocks.begin() + static_cast<std::ptrdiff_t>(missing));
            cut.packed[std::to_underlying(DimensionId::overworld)] = std::move(listed);
            MemoryFilesystem packed;
            auto dir = open(packed);
            const auto saved = dir.checkpoint_columns(std::move(cut));
            require(saved.has_value() == all, saved ? "a host is missing" : saved.error());
            if (!all) continue;
            const auto names = complete.list(root).value();
            require(packed.list(root).value() == names, "the same files");
            for (const auto& name : names)
                require(complete.read_file(root / name).value() == packed.read_file(root / name).value(), "the bytes of " + name);
        }
    }
}

CIRCUIT_TEST("a live save keeps a change to the same column after the cut") {
    MemoryFilesystem disk;
    const auto id = versions[1];
    auto dir = open_world(disk, id);
    auto c = state(id, 0);
    c.state.level(DimensionId::overworld).chunks.push_back({{}, 1, ChunkLevel::unloaded, 34, 34});
    dir.checkpoint_columns(c).value();
    LiveWriter writer(dir);
    const std::array keys{ChunkKey{DimensionId::overworld, {}}};
    const auto tick = [&] {
        c.state.level(DimensionId::overworld).chunks.front().generation++;
        writer.append(input(++c.state.time), true).value();
        writer.mark_dirty(c.state.time, keys);
    };
    tick();
    disk.fail_once(disk.operations(), "disk full during preparation");
    writer.prepare([c] { return c; }).value();
    Gate gate;
    writer.start([c, &gate] { gate.stop(); return c; }).value();
    gate.wait();
    tick();
    gate.release.release();
    const auto result = writer.poll(15s);
    require(result && result->status && result->warning.contains("disk full"), "early failure reported separately");
    writer.start([c] { return c; }).value();
    require(writer.poll(15s).value().status.has_value(), "second save");
    auto image = disk.crashed();
    require(open_world(image, id).recover().value().value().checkpoint == c, "post-cut dirt survived publication");
}

CIRCUIT_TEST("a crash or full disk at each live publication operation preserves every confirmed tick") {
    enum class Log { ordinary, framed, switching };
    for (const auto id : versions) for (const auto log : {Log::ordinary, Log::framed, Log::switching}) for (bool crash : {false, true}) {
        const bool framed = log == Log::framed;
        for (std::size_t step = 0;; ++step) {
            require(step < 32, "bounded publication");
            MemoryFilesystem disk;
            auto dir = open_world(disk, id);
            dir.checkpoint_columns(state(id, 0)).value();
            LiveWriter writer(dir);
            if (framed) {
                writer.activate([id] { return state(id, 0); }, input(1), {}).status.value();
                writer.append({1, {}}, true).value();
            } else writer.append(input(1), true).value();
            Gate gate;
            writer.start([&] {
                gate.stop();
                auto c = state(id, 1);
                c.state.level(DimensionId::overworld).chunks.push_back({{}, 1, ChunkLevel::unloaded, 34, 34});
                return c;
            }, {}, log == Log::switching ? std::optional<std::uint64_t>(20) : std::nullopt).value();
            gate.wait();
            writer.append(input(2), true).value();
            const auto at = disk.operations() + step;
            if (crash) disk.crash_at(at);
            else disk.fail_once(at, "no space left on device");
            gate.release.release();
            auto result = writer.poll(15s).value();
            for (bool visible : {false, true}) {
                auto image = disk.crashed(nullptr, visible);
                auto reader = open_world(image, id);
                const auto recovered = reader.recover({}, 2);
                require(recovered && *recovered && reader.last_tick() == 2 && (**recovered).inputs.back() == input(2),
                        std::format("recover after operation {}", step));
                const auto base = (**recovered).checkpoint.state.time;
                if (base == 1) expect(disk.crashed(nullptr, visible), id, 0, 2, true);
                else require(!result.status && base == 0, "no false success");
                require(log == Log::ordinary || base != 1 || reader.uses_prefix_wal(), "the log that belongs to the new checkpoint");
            }
            require(!result.status || writer.framed() == (log != Log::ordinary), "the format of the log");
            if (!result.status) {
                require(!writer.append(input(3), true) && !dir.logging(), "stop after a failed publication");
                if (!crash) require(result.status.error().contains("no space"), "full disk reported");
            }
            if (disk.operations() <= at) break;
        }
    }
}

CIRCUIT_TEST("a live save changes the log format with the first group of the next tick, and not without one") {
    for (const auto id : versions) for (const int group : {0, 1, 2, 3}) {
        MemoryFilesystem disk;
        auto dir = open_world(disk, id);
        dir.checkpoint_columns(state(id, 0)).value();
        LiveWriter writer(dir);
        writer.append(input(1), true).value();
        Gate gate;
        writer.start([&] { gate.stop(); return state(id, 1); }, {}, std::uint64_t{20} + group - 1).value();
        gate.wait();
        // Group 0: nothing of this tick belongs to it. Group 3: no tick comes.
        const TickInput second{2, {{20, SetDayTime{2}}, {21, SetDayTime{3}}, {22, SetDayTime{4}}}}, third{3, {{30, SetDayTime{5}}}};
        if (group != 3) {
            writer.append(second, true).value();
            writer.append(third, false).value();
        }
        gate.release.release();
        writer.poll(15s).value().status.value();
        const bool changed = group == 1 || group == 2;
        require(writer.framed() == changed, "a group of its own begins the new log");
        const Tick last = group == 3 ? 1 : 3;
        const TickInput open{last + 1, {{40, SetDayTime{6}}}};
        require(writer.append(open, true, true).has_value() == changed, "a prefix at once");
        auto image = disk.crashed();
        auto reader = open_world(image, id);
        const auto read = reader.recover().value().value();
        require(read.checkpoint.state.time == 1 && reader.uses_prefix_wal() == changed, "the new checkpoint and its log");
        auto expected = group == 3 ? std::vector<TickInput>{} : std::vector{second, third};
        if (changed) expected.push_back(open);
        require(read.inputs == expected && reader.last_tick() == last + changed, "every input once and in order");
    }
}

CIRCUIT_TEST("a full live log buffer waits for publication and writes the next record once") {
    const auto id = versions[0];
    const auto patch = ComponentPatch::make(769, {{3, std::vector<std::byte>(1u << 20)}}, {}, {});
    const auto large = [&](Tick tick, unsigned count) {
        TickInput in{tick, {}};
        for (unsigned i = 0; i < count; ++i)
            in.commands.push_back({tick * 100 + i, SetPlayerSlot{{4, 9}, 36, {5, 1, 0, patch}}});
        return in;
    };
    const auto first = large(2, 63), next = large(3, 2);
    for (const bool fail : {false, true}) {
        struct Full : MemoryFilesystem {
            std::binary_semaphore written{0};
            bool watch{};
            Status append(const Path& p, std::span<const std::byte> data, bool sync) override {
                auto ok = MemoryFilesystem::append(p, data, sync);
                if (std::exchange(watch, false)) written.release();
                return ok;
            }
        } disk;
        auto dir = open_world(disk, id);
        dir.checkpoint_columns(state(id, 0)).value();
        LiveWriter writer(dir);
        writer.activate([&] { return state(id, 0); }, input(1), {}).status.value();
        writer.append({1, {}}, true).value();
        Gate staging;
        writer.start([&] {
            staging.stop();
            if (fail) throw std::runtime_error("failed while staging");
            return state(id, 1);
        }).value();
        staging.wait();
        writer.append(first, false).value();
        disk.watch = true;
        auto appending = std::async(std::launch::async, [&] { return writer.append(next, true); });
        const bool written = disk.written.try_acquire_for(10s);
        const bool waiting = appending.wait_for(100ms) == std::future_status::timeout;
        staging.release.release();
        const auto status = appending.get();
        require(written && waiting, "the second record waits without holding the handoff lock");
        const auto result = writer.poll(15s).value();
        if (fail) {
            require(!status && status.error().contains("failed while staging") && !result.status && !dir.logging(),
                    "both calls report a failed publication");
            continue;
        }
        require(status && result.status && writer.durable() == 3, "the waiting tick synced both copies");
        writer.append({4, {}}, true).value();
        auto image = disk.crashed();
        auto reader = open_world(image, id);
        const auto r = reader.recover().value().value();
        require(r.checkpoint.state.time == 1 && r.notes.empty() && r.inputs.size() == 3 &&
                r.inputs[0] == first && r.inputs[1] == next && r.inputs[2] == TickInput{4, {}}, "no gap or duplicate");
    }
}

CIRCUIT_TEST("a failed live log sync is never retried and a short write never admits a later tick") {
    const auto id = versions[1];
    for (const auto failure : {"old sync", "short write", "catch-up sync", "memory"}) {
        Disk disk;
        auto dir = open_world(disk, id);
        dir.checkpoint_columns(state(id, 0)).value();
        LiveWriter writer(dir);
        writer.append(input(1), true).value();
        Gate staging;
        const std::string_view fault(failure);
        writer.start([&] {
            staging.stop();
            if (fault == "memory") throw std::bad_alloc();
            return state(id, 1);
        }).value();
        staging.wait();
        if (fault == "old sync") disk.fail_sync_once(disk.operations());
        if (fault == "short write") disk.fail_once(disk.operations(), "short write");
        if (fault == "catch-up sync") {
            disk.pause = disk.fail_copy = true;
            disk.successor = root / storage::segment_name(1, 2);
        }
        const auto logged = writer.append(input(2), true);
        require(logged.has_value() == (fault == "memory" || fault == "catch-up sync"), failure);
        staging.release.release();
        if (disk.fail_copy) {
            disk.copying.wait();
            disk.copying.release.release();
        }
        auto result = writer.poll(15s).value();
        require(!result.status && !writer.append(input(3), true), "no later tick");
        if (fault == "memory") require(result.status.error().contains("memory"), "allocation failure reported");
        require(disk.syncs == (disk.fail_copy ? 3u : 2u), "no retry");
        expect(disk.crashed(), id, 0, logged ? 2 : 1);
    }
}

CIRCUIT_TEST("a failed mirror sync between rename and publication stops the writer") {
    const auto id = versions[0];
    for (bool successor : {false, true}) {
        Disk disk;
        auto dir = open_world(disk, id);
        dir.checkpoint_columns(state(id, 0)).value();
        LiveWriter writer(dir);
        writer.append(input(1), false).value();
        disk.pause = true;
        writer.start([id] { return state(id, 1); }).value();
        disk.switching.wait();
        require(disk.syncs == 1, "cut synced even without a scheduled barrier");
        writer.append(input(2), true).value();
        disk.fail_sync_once(disk.operations() + successor);
        require(!writer.append(input(3), true), "sync error reaches the owner");
        expect(disk.crashed(), id, 0, successor ? 3 : 2);
        expect(disk.crashed(nullptr, true), id, 1, 2);
        disk.switching.release.release();
        require(!writer.poll(15s).value().status && !writer.append(input(4), true), "terminal despite a successful rename");
        require(disk.syncs == (successor ? 5u : 4u), "no further sync");
        expect(disk.crashed(), id, 1, 2);
    }
}

CIRCUIT_TEST("a save keeps process and machine crash guarantees for the default twenty tick interval") {
    const auto id = versions[1];
    Disk disk;
    auto dir = open_world(disk, id);
    dir.checkpoint_columns(state(id, 0)).value();
    LiveWriter writer(dir);
    for (Tick t = 1; t <= 20; ++t) writer.append(input(t), t == 20).value();
    Gate gate;
    writer.start([&] { gate.stop(); return state(id, 20); }).value();
    gate.wait();
    for (Tick t = 21; t <= 39; ++t) writer.append(input(t), false).value();
    expect(disk.process_crash(), id, 0, 39);
    expect(disk.crashed(), id, 0, 20);
    std::mt19937_64 rng(7);
    for (bool ordered : {false, true}) {
        for (int i = 0; i < 50; ++i) {
            auto image = disk.power_loss(rng, ordered);
            auto reader = open_world(image, id);
            auto recovered = reader.recover({}, 20);
            require(recovered && *recovered && reader.last_tick() >= 20, "the last scheduled barrier survived");
            Tick next = 0;
            for (const auto& in : (**recovered).inputs) require(in == input(++next), "only an ordered prefix");
        }
    }
    writer.append(input(40), true).value();
    expect(disk.crashed(), id, 0, 40);
    gate.release.release();
    writer.poll(15s).value().status.value();
    expect(disk.crashed(), id, 20, 40);
    expect(disk.crashed(), id, 0, 40, true);
}

} // namespace
