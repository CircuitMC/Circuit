// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "memory_fs.hpp"
#include <circuit/contracts/version.hpp>
#include <circuit/storage/world_directory.hpp>
#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <zlib.h>

namespace {
using namespace circuit::contracts;
using circuit::test::MemoryFilesystem;
using circuit::test::require;
namespace storage = circuit::storage;
using storage::Path;
using storage::WorldDirectory;
using Bytes = std::vector<std::byte>;
using Inputs = std::vector<TickInput>;

constexpr auto enabled = storage::WalMode::prefixes;
constexpr auto versions = std::array{"java-1.21.4", "java-1.21.8"};
constexpr circuit::entity::Uuid space{61, 59};
const std::string rules(player_rules);
const Path root("/prefix");
const TickInput first{1, {{1, PlayerSneak{{3, 4}, true}}, {3, PlayerUseAnimal{{3, 4}, {1}, 0, true}}}};
const TickInput later{1, {{7, PlayerSneak{{3, 4}, false}}}};
const TickInput tail{1, {{9, SetDayTime{45}}}};
const TickInput next{2, {{11, SetDayTime{77}}}};

storage::Checkpoint snapshot(std::string id, std::uint64_t tick) {
    circuit::gameplay::WorldDump dump;
    dump.time = tick;
    dump.entity_namespace = space;
    dump.next_entity_id = 1;
    return {std::move(id), rules, 7, std::move(dump), {}};
}

WorldDirectory open_world(storage::Filesystem& fs, const std::string& id, const Path& path = root) {
    return {fs, path, id, rules, space, enabled};
}

TickInput joined(TickInput input, const TickInput& more) {
    input.commands.insert(input.commands.end(), more.commands.begin(), more.commands.end());
    return input;
}

bool reported(const storage::Recovery& r, std::string_view text) {
    return std::ranges::any_of(r.notes, [&](const auto& line) { return line.contains(text); });
}

void refuse(MemoryFilesystem& fs, const std::string& id) {
    auto reader = open_world(fs, id);
    require(!reader.recover() && !reader.logging(), "malformed history must stop recovery");
    require(!reader.checkpoint_columns(snapshot(id, 0)), "cannot overwrite an unreadable history");
}

void replace(Bytes& bytes, std::size_t offset, std::uint64_t value, std::size_t width = 8) {
    for (std::size_t i = 0; i < width; ++i) bytes.at(offset + i) = std::byte(value >> (8 * i));
}

void checksum(Bytes& bytes, std::size_t offset, std::span<const std::byte> data) {
    replace(bytes, offset, crc32(0, reinterpret_cast<const Bytef*>(data.data()), static_cast<uInt>(data.size())), 4);
}

CIRCUIT_TEST("prefix capability leaves ordinary histories unchanged up to explicit column activation") {
    for (const auto* id : versions) {
        MemoryFilesystem ordinary, opt;
        WorldDirectory old(ordinary, root, id, rules, space);
        auto writer = open_world(opt, id);
        for (auto* w : {&old, &writer}) {
            require(!w->checkpoint_with_prefix(snapshot(id, 0), first), "activation needs a prior writable log");
            w->checkpoint(snapshot(id, 0)).value();
            require(!w->checkpoint_with_prefix(snapshot(id, 0), first), "no single-file activation");
            w->checkpoint_columns(snapshot(id, 0)).value();
            require(!w->append_prefix(first), "no prefix in WAL 18");
            w->append(first, true).value();
            require(!w->uses_prefix_wal() && w->last_tick() == 1, "ordinary input");
        }
        const auto names = ordinary.list(root).value();
        require(names == opt.list(root).value(), "same files");
        for (const auto& name : names) require(ordinary.read_file(root / name) == opt.read_file(root / name), "same bytes");
        require(!old.checkpoint_with_prefix(snapshot(id, 1), next), "default owner cannot activate");
        auto copy = ordinary.crashed();
        WorldDirectory unsupported(copy, root, id, std::string(identity_rules), space, enabled);
        require(!unsupported.acquire(), "only player rules");
        auto rec = writer.recover().value().value();
        require(rec.inputs == Inputs{first} && !writer.checkpoint_with_prefix(snapshot(id, 1), next), "save after recovery first");
        writer.checkpoint_columns(snapshot(id, 1)).value();
        const auto before = opt.operations();
        for (const auto& bad : {first, TickInput{2, {}}, TickInput{3, next.commands}, TickInput{2, {{3, SetDayTime{1}}}},
                                TickInput{2, {{4, SetDayTime{4}}, {4, SetDayTime{5}}}},
                                TickInput{2, {{5, SetGameRule{"spawnChunkRadius", 0}}}},
                                TickInput{2, {{5, PlayerUseAnimal{{3, 4}, {1}, 2, true}}}}}) {
            require(!writer.checkpoint_with_prefix(snapshot(id, 1), bad), "invalid opening");
        }
        require(before == opt.operations() && writer.logging() && !writer.uses_prefix_wal(), "rejection leaves old history writable");
        writer.checkpoint_with_prefix(snapshot(id, 1), next).value();
        require(writer.uses_prefix_wal() && writer.last_tick() == 1, "activate without closing");
    }
}

CIRCUIT_TEST("a published WAL prefix survives every later torn tail and closes exactly once on recovery") {
    for (const auto* id : versions) {
        MemoryFilesystem fs;
        auto writer = open_world(fs, id);
        writer.checkpoint_columns(snapshot(id, 0)).value();
        writer.checkpoint_with_prefix(snapshot(id, 0), first).value();
        const auto file = root / storage::segment_name(0, 2);
        const auto opening = fs.read_file(file)->size();
        require(!writer.checkpoint_columns(snapshot(id, 0)) && !writer.begin_checkpoint(0) &&
                !writer.prepare_columns(snapshot(id, 0)), "no checkpoint at an open tick");
        require(!writer.append_prefix(first) && !writer.append_prefix(next) && !writer.append(next, true),
                "strict order and tick");
        require(!writer.append_prefix({1, {{5, SetGameRule{"spawnChunkRadius", 0}}}}), "unavailable derived ticket");
        writer.append_prefix(later).value();
        const auto second = fs.read_file(file)->size();
        const auto suspended = fs.crashed();
        require(writer.last_tick() == 0, "time stays at the completed tick");
        writer.append(tail, true).value();
        require(writer.last_tick() == 1 && !writer.append(tail, true), "one tail");
        const auto bytes = fs.read_file(file).value();
        const auto pair = joined(first, later);
        const auto full = joined(pair, tail);
        for (std::size_t n = 0; n <= bytes.size(); ++n) {
            auto disk = fs.crashed();
            disk.write_file(file, std::span(bytes).first(n)).value();
            if (n < opening) {
                refuse(disk, id);
                continue;
            }
            auto reader = open_world(disk, id);
            auto recovery = reader.recover().value().value();
            const Inputs expected{n == bytes.size() ? full : n >= second ? pair : first};
            require(recovery.inputs == expected && reader.last_tick() == 1 && !reader.logging(), "exactly one merged tick");
            require(reported(recovery, "closed interrupted prefix") == (n < bytes.size()), "implicit closure note");
            require(reported(recovery, "discarded") == (n != opening && n != second && n != bytes.size()), "short tail note");
        }
        auto crashed = suspended.crashed();
        auto reader = open_world(crashed, id);
        require(reader.recover().value().value().inputs == Inputs{pair}, "prefix append is synchronous");
        reader.checkpoint_columns(snapshot(id, 1)).value();
        reader.append_prefix(next).value();
        reader.append({2, {}}, true).value();
        const auto recovered = reader.recover().value().value();
        require(recovered.checkpoint.state.time == 1 && recovered.inputs == Inputs{next} && recovered.notes.empty(),
                "replay does not repeat the prefix and empty tail is a real close");
        crashed.write_file(root / "gen-00000000000000000001-0000000003.bin", {}).value();
        const auto fallback = reader.recover().value().value();
        require(fallback.inputs == Inputs{pair, next} && reader.last_tick() == 2, "recovered boundary remains replayable");
    }
}

CIRCUIT_TEST("WAL frames are bound to their kind, position, world and generation even across fallback") {
    for (const auto* id : versions) {
        MemoryFilesystem disk;
        auto w = open_world(disk, id);
        w.checkpoint_columns(snapshot(id, 0)).value();
        const auto old = disk.crashed();
        w.checkpoint_with_prefix(snapshot(id, 0), first).value();
        const auto path = root / storage::segment_name(0, 2);
        const auto one = disk.read_file(path).value();
        w.append_prefix(later).value();
        const auto cut = disk.read_file(path)->size();
        w.append(tail, true).value();
        auto reject = [&](const Bytes& bytes) {
            for (bool fallback : {false, true}) {
                auto copy = disk.crashed();
                copy.write_file(path, bytes).value();
                if (fallback) copy.write_file(root / "gen-00000000000000000000-0000000002.bin", {}).value();
                refuse(copy, id);
            }
        };
        auto omitted = disk.read_file(path).value();
        omitted.erase(omitted.begin() + one.size(), omitted.begin() + cut);
        reject(omitted);
        for (std::size_t n = 0; n < one.size(); ++n) {
            auto damaged = one;
            damaged[n] ^= std::byte{1};
            reject(damaged);
        }
        constexpr std::size_t segment = 52, body = segment + 12;
        // A complete first frame with a repaired CRC must still be a prefix
        // with ordinal 0, the expected namespace, base tick and generation.
        for (auto offset : {0, 1, 9, 17, 25, 33}) {
            auto damaged = one;
            damaged[body + offset] ^= std::byte{1};
            checksum(damaged, segment + 8, std::span(damaged).subspan(body));
            reject(damaged);
        }
        for (auto offset : {0u, 52u}) {
            auto mixed = old.crashed();
            mixed.append(root / storage::segment_name(0, 1), std::span(one).subspan(offset), true).value();
            refuse(mixed, id);
        }
        auto marked = disk.crashed();
        WorldDirectory ordinary(marked, root, id, rules, space);
        const auto unsupported = ordinary.recover();
        require(!unsupported && unsupported.error().contains("version 19"), "no implicit upgrade or fallback");
    }
}

CIRCUIT_TEST("empty WAL 19 generations retain admissions across reopens and require continuity on fallback") {
    for (const auto* id : versions) {
        MemoryFilesystem disk;
        auto w = open_world(disk, id);
        w.checkpoint_columns(snapshot(id, 0)).value();
        w.checkpoint_with_prefix(snapshot(id, 0), first).value();
        w.append(tail, true).value();
        for (std::uint64_t generation = 3; generation <= 5; ++generation) {
            w.checkpoint_columns(snapshot(id, 1)).value();
            require(!w.append_prefix({2, {{9, SetDayTime{1}}}}) && !w.append({2, {{8, SetDayTime{2}}}}, true),
                    "a new segment cannot reuse a prior admission");
            const auto empty = disk.read_file(root / storage::segment_name(1, generation)).value();
            require(empty.size() == 52 && empty[7] == std::byte{19} && empty[16] == std::byte(generation) &&
                    empty[24] == std::byte(space.high) && empty[32] == std::byte(space.low) && empty[40] == std::byte{9},
                    "admission, namespace and generation in the header");
            const auto restored = w.recover().value().value();
            require(restored.inputs.empty() && w.uses_prefix_wal() && w.last_tick() == 1, "restart without new input");
        }
        const auto last = root / storage::segment_name(1, 5);
        for (const auto& [offset, value] : std::array<std::pair<int, int>, 6>{{{8, 2}, {16, 4}, {24, 9}, {32, 7}, {40, 0}, {40, 10}}}) {
            auto copy = disk.crashed();
            auto bytes = copy.read_file(last).value();
            replace(bytes, offset, value);
            checksum(bytes, 48, std::span(bytes).first(48));
            copy.write_file(last, bytes).value();
            // A plausible positive bound can be checked against its predecessor
            // when replaying both generations.
            if (offset == 40 && value == 10)
                copy.write_file(root / "gen-00000000000000000001-0000000005.bin", {}).value();
            refuse(copy, id);
        }
        w.checkpoint_columns(snapshot(id, 1)).value();
        w.append_prefix(next).value();
        require(w.recover().value().value().inputs == Inputs{next}, "a cancellation gap is legal");
    }
}

CIRCUIT_TEST("a crash during promotion publishes either the old history or the closed state with its first prefix") {
    for (const auto* id : versions) {
        bool ambiguous = false, complete = false;
        for (std::size_t step = 0; step < 32 && !complete; ++step) {
            MemoryFilesystem fs;
            auto w = open_world(fs, id);
            w.checkpoint_columns(snapshot(id, 0)).value();
            w.append(first, false).value();
            w.append({2, {}}, true).value();
            const TickInput start{3, next.commands};
            fs.crash_at(fs.operations() + step);
            complete = w.checkpoint_with_prefix(snapshot(id, 2), start).has_value();
            for (const bool visible : {false, true}) {
                auto disk = fs.crashed(nullptr, visible);
                auto reader = open_world(disk, id);
                auto r = reader.recover().value().value();
                if (!reader.uses_prefix_wal()) {
                    require(!complete && r.checkpoint.state.time == 0 && r.inputs == Inputs{first, {2, {}}},
                            "old log still owns both ticks");
                } else {
                    require(r.checkpoint.state.time == 2 && r.inputs == Inputs{start} &&
                            reported(r, "closed interrupted prefix"), "prefix and snapshot published together");
                    if (!complete) {
                        ambiguous = true;
                        require(!w.logging() && !w.checkpoint_columns(snapshot(id, 2)), "recovery required after rename");
                    }
                }
                reader.checkpoint_columns(snapshot(id, reader.last_tick())).value();
                require(reader.recover().value().value().inputs.empty(), "resave without repeating the prefix");
            }
        }
        require(complete && ambiguous, "covered manifest replacement and final sync");
        MemoryFilesystem fs;
        auto w = open_world(fs, id);
        w.checkpoint_columns(snapshot(id, 0)).value();
        w.checkpoint_with_prefix(snapshot(id, 0), first).value();
        fs.fail_once(fs.operations(), "disk full");
        require(!w.append_prefix(later) && !w.logging() && !w.append(tail, true), "stop on a partial append");
        require(!w.checkpoint_columns(snapshot(id, 0)), "do not rotate a broken log");
        require(w.recover().value().value().inputs == Inputs{first}, "only the published input survived");
    }
}

CIRCUIT_TEST("a POSIX prefix history reopens with its activation and admits the following whole tick") {
    for (const auto* id : versions) {
        auto name = (std::filesystem::temp_directory_path() / "circuit-prefix-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "temporary world");
        struct Cleanup {
            Path path;
            ~Cleanup() {
                std::error_code ignored;
                std::filesystem::remove_all(path, ignored);
            }
        } temporary{name};
        storage::PosixFilesystem fs;
        {
            auto w = open_world(fs, id, name);
            w.checkpoint_columns(snapshot(id, 0)).value();
            w.checkpoint_with_prefix(snapshot(id, 0), first).value();
            w.append_prefix(later).value();
        }
        {
            auto w = open_world(fs, id, name);
            require(w.recover().value().value().inputs == Inputs{joined(first, later)}, "durable prefixes");
            w.checkpoint_columns(snapshot(id, 1)).value();
            w.append(next, true).value();
        }
        auto reader = open_world(fs, id, name);
        const auto result = reader.recover().value().value();
        require(result.checkpoint.state.time == 1 && result.inputs == Inputs{next} && result.notes.empty(),
                "new log starts after the recovered tick");
    }
}
} // namespace
