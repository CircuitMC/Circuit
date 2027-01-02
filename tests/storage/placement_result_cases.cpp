// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>
#include <array>
#include <utility>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
namespace runtime = circuit::runtime;
constexpr auto versions = std::array{"java-1.21.4", "java-1.21.8"};
constexpr auto surface = DimensionId::overworld;

struct Paired {
    const VersionBundle& bundle;
    runtime::EngineOptions options{};
    std::unique_ptr<runtime::Engine> strict, oracle;
    Admissions admit;

    explicit Paired(const char* id, bool live = false) : bundle(**BundleRegistry::select_for_replay(id, portal_rules)) {
        if (live) options.chunk_lifecycle = runtime::ChunkLifecycle::live;
        WorldDump state;
        state.entity_namespace = circuit::entity::Uuid{93, 221};
        state.next_entity_id = 1;
        open(state);
    }

    void open(const WorldDump& state) {
        strict = runtime::strict_engine_factory()(bundle, 93, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 93, options, &state);
        require(strict->dump() == oracle->dump() && strict->placement_updates().empty() &&
                oracle->placement_updates().empty(), "loading preserves state without old callbacks");
    }

    void restart(const WorldDump& state) {
        const storage::Checkpoint image{std::string(bundle.id), std::string(portal_rules), 93, state, {}};
        const auto bytes = storage::encode_checkpoint(image);
        const auto restored = storage::decode_checkpoint(bytes);
        require(restored && *restored == image, "checkpoint contains the saved interior and results");
        open(restored->state);
        require(strict->dump() == state, "same restored dump");
    }

    auto prefix(std::vector<CommandBody> commands) {
        const auto batch = admit(std::move(commands));
        auto receipt = strict->apply_command_prefix(batch);
        require(receipt == oracle->apply_command_prefix(batch), "same frozen placement receipt");
        return receipt;
    }

    WorldDump run(std::vector<CommandBody> commands = {}) {
        const auto batch = admit(std::move(commands));
        const TickInput input{strict->time() + 1, batch};
        const auto decoded = decode_tick_input(encode_tick_input(input));
        require(decoded == input, "replay input with original admission ids");
        strict->advance(batch);
        oracle->advance(decoded->commands);
        const auto state = strict->dump();
        require(state == oracle->dump() && digest(state) == digest(oracle->dump()), "identical resulting world");
        require(strict->trace() == oracle->trace() && strict->events() == oracle->events() &&
                std::ranges::equal(strict->placement_updates(), oracle->placement_updates()), "events and outcomes");
        require(strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                "same subscriptions and persistent dirty set");
        return state;
    }

    void result(std::size_t index, PlacementStatus status, std::uint32_t count = 0) const {
        const auto records = strict->placement_updates();
        require(index < records.size() && records[index].result.status == status &&
                records[index].result.changed == count, "placement outcome");
    }
};

CommandBody objective() { return ScoreMutation{ScoreMutation::Create{"total", "results"}}; }

StoredPlacement line(BlockPos from, BlockPos to, BlockState state = blocks::stone()) {
    return {from, to, state.raw(), true, {}, {{false, std::vector<ScoreKey>{{"value", "total"}}},
                                              {true, std::vector<ScoreKey>{{"ok", "total"}}}}};
}

void scores(const WorldDump& state, int result) {
    const auto board = Scoreboard::restore(state.scores.image());
    require(board && board->get({"value", "total"}) == result &&
            board->get({"ok", "total"}) == int(result != 0), "actual result and success");
}

CIRCUIT_TEST("stored fills borrow only missing interior columns and release before the next command") {
    constexpr BlockPos from{194, -60, 11}, to{416, -60, 11}, interior{310, -60, 11};
    const auto paint = line(from, to, blocks::glass());
    for (auto version : versions) for (bool live : {false, true}) {
        Paired pair(version, live);
        const auto initial = pair.run({ticket(1, chunk_of(from), 0), ticket(2, chunk_of(to), 0), objective()});
        require(!pair.strict->block(surface, interior), "only the endpoints have load tickets");
        auto malformed = paint;
        // A modeled block cannot use the fallback registry encoding.
        malformed.state = registry_block("glass").raw();
        const auto invalid = pair.run({malformed});
        pair.result(0, PlacementStatus::unavailable);
        require(invalid.overworld().chunks.size() == initial.overworld().chunks.size() &&
                state_at(invalid, from).is_air(), "invalid state rejected without borrowing a column");
        auto receipt = pair.prefix({paint});
        require(receipt.placements.size() == 1 && receipt.placements[0].result.changed == 223,
                "both official versions write all 223 cells");
        auto after = pair.run();
        pair.result(0, PlacementStatus::placed, 223);
        scores(after, 223);
        const auto dirty = pair.strict->persistence();
        require(dirty.world && std::ranges::find(dirty.columns, ChunkKey{surface, chunk_of(interior)}) != dirty.columns.end(),
                "interior and score remain dirty");
        require(initial.tickets == after.tickets && !pair.strict->block(surface, interior), "no lasting ticket");
        for (auto x = from.x; x <= to.x; ++x)
            require(state_at(after, {x, -60, 11}).raw() == paint.state, "no holes in the saved interval");
        const auto& chunks = after.overworld().chunks;
        const auto it = std::ranges::find(chunks, chunk_of(interior), &LevelDump::Chunk::pos);
        require(it != chunks.end() && it->level == ChunkLevel::unloaded && !it->resumes &&
                it->inhabited_time == 0, "temporary border never simulates");
        pair.restart(after);
        auto repeat = pair.run({paint, paint});
        pair.result(0, PlacementStatus::unchanged);
        pair.result(1, PlacementStatus::unchanged);
        scores(repeat, 0);
        require(initial.tickets == repeat.tickets && !pair.strict->block(surface, interior), "also released on no change");
        pair.restart(repeat);
        pair.run({ticket(3, chunk_of(interior), 0)});
        require(pair.strict->block(surface, interior) == blocks::glass(), "permanent reload sees the saved change");
    }
}

CIRCUIT_TEST("stored placement checks both original corners, vertical bounds and the executing block limit") {
    constexpr BlockPos a{-1, 63, -49}, b{-49, 63, -1};
    for (auto version : versions) {
        Paired pair(version);
        const auto region = line(a, b);
        auto single = line(a, a);
        single.fill = false;
        pair.run({ticket(1, chunk_of(a), 0), ticket(2, chunk_of(b), 0), objective()});
        require(!pair.strict->block(surface, {-49, 63, -49}) && !pair.strict->block(surface, {-1, 63, -1}),
                "the other diagonal has no tickets");
        const auto before = pair.run({line(a, {48, 63, 48}), line({world_border, 0, 0}, {world_border, 0, 0}),
                                      line({-world_border - 1, 0, 0}, {-world_border - 1, 0, 0}),
                                      line({-1, 320, -49}, {-1, 320, -49}),
                                      line({-1, -65, -49}, {-1, -65, -49})});
        pair.result(0, PlacementStatus::unloaded);
        pair.result(1, PlacementStatus::unloaded);
        pair.result(2, PlacementStatus::unloaded);
        pair.result(3, PlacementStatus::outside);
        pair.result(4, PlacementStatus::outside);
        scores(before, 0);
        require(state_at(before, a).is_air(), "invalid endpoints leave the first block untouched");
        auto denied = pair.run({SetGameRule{"commandModificationBlockLimit", 1}, region});
        pair.result(0, PlacementStatus::too_many);
        scores(denied, 0);
        require(denied.overworld().chunks.size() == before.overworld().chunks.size() && state_at(denied, a).is_air(),
                "no speculative columns beyond the executing limit");
        pair.run({SetGameRule{"commandModificationBlockLimit", 0}, line(a, a), single});
        pair.result(0, PlacementStatus::too_many);
        pair.result(1, PlacementStatus::placed, 1);
        const auto placed = pair.run({SetGameRule{"commandModificationBlockLimit", 2401}, region});
        pair.result(0, PlacementStatus::placed, 2400);
        scores(placed, 2400);
        require(state_at(placed, {-33, 63, -31}) == blocks::stone() && state_at(placed, b) == blocks::stone(),
                "the original loaded corners permit the full reversed diagonal");
    }
}

CIRCUIT_TEST("oversized stored fills honor endpoint priority and the live rule before any interior access") {
    constexpr BlockPos a{-1, 63, -49}, b{32767, 63, -49}, high{-1, 320, -49}, far{world_border, 63, -49};
    constexpr BlockPos wide{StoredPlacement::max_fill - 1, 63, -49};
    for (auto version : versions) {
        Paired pair(version);
        const auto start = pair.run({ticket(1, chunk_of(a), 0), ticket(2, chunk_of(b), 0), ticket(3, chunk_of(wide), 0), objective()});
        const auto dry = pair.run({SetGameRule{"commandModificationBlockLimit", 32768},
                                   line(far, a), line(a, far), line(high, {4096, 63, -49}),
                                   line({4096, 63, -49}, high), line(b, a)});
        pair.result(0, PlacementStatus::unloaded);
        pair.result(1, PlacementStatus::unloaded);
        pair.result(2, PlacementStatus::outside);
        pair.result(3, PlacementStatus::unloaded);
        pair.result(4, PlacementStatus::too_many);
        scores(dry, 0);
        require(dry.overworld().chunks.size() == start.overworld().chunks.size(), "no speculative column access");
        const auto one = pair.run({line(a, a)});
        pair.result(0, PlacementStatus::placed, 1);
        scores(one, 1);
        const auto denied = pair.run({SetGameRule{"commandModificationBlockLimit", 5'000'000}, line(wide, a)});
        pair.result(0, PlacementStatus::capacity);
        scores(denied, 1);
        require(denied.overworld().chunks.size() == one.overworld().chunks.size() &&
                state_at(denied, a) == blocks::stone() && state_at(denied, wide).is_air(),
                "raising the rule cannot exceed the hard editing budget or overwrite either target");
        pair.restart(denied);
        // Recorded: a raised rule lets larger boxes through.
        const auto large = pair.run({SetGameRule{"commandModificationBlockLimit", 32769}, line(b, a)});
        pair.result(0, PlacementStatus::placed, 32768); // one of them is stone already
        scores(large, 32768);
        require(state_at(large, b) == blocks::stone(), "the far end is filled");
    }
}

CIRCUIT_TEST("borrowed columns keep delayed updates and reject exhausted generations before editing either end") {
    constexpr BlockPos a{0, 64, 0}, b{128, 64, 0}, middle{64, 64, 0};
    for (auto version : versions) for (bool live : {false, true}) {
        Paired pair(version, live);
        pair.run({ticket(1, chunk_of(a), 0), ticket(2, chunk_of(b), 0), objective()});
        const auto paint = line(a, b);
        auto image = pair.run({paint});
        auto& level = image.level(surface);
        const auto pos = chunk_of(middle);
        auto column = std::ranges::find(level.chunks, pos, &LevelDump::Chunk::pos);
        require(column != level.chunks.end() && column->level == ChunkLevel::unloaded, "saved interior");
        level.ticks.push_back({TickList::fluid, {{64, 65, 0}, BlockType::water, column->saved_at + 5, 0,
                                                 level.next_suborder++}});
        pair.restart(image);
        auto twice = pair.run({paint, paint});
        const auto& current = twice.overworld();
        const auto changed = std::ranges::find(current.chunks, pos, &LevelDump::Chunk::pos);
        require(changed != current.chunks.end() && changed->saved_at == twice.time &&
                current.ticks.size() == 1 && current.ticks.front().tick.due == changed->saved_at + 5,
                "two visits in one tick preserve the remaining delay");
        pair.restart(twice);
        auto loaded = pair.run({ticket(3, pos, 0)});
        require(loaded.overworld().ticks.size() == 1 && loaded.overworld().ticks.front().tick.due == loaded.time + 5,
                "a durable ticket resumes the same pending tick");
        column->generation = UINT32_MAX;
        pair.open(image);
        auto rejected = pair.run({line(a, b, blocks::air())});
        pair.result(0, PlacementStatus::unavailable);
        require(state_at(rejected, a) == blocks::stone() && state_at(rejected, middle) == blocks::stone() &&
                state_at(rejected, b) == blocks::stone(), "no partial mutation before exhausted column");
        scores(rejected, 129);
    }
}

CIRCUIT_TEST("stored setblock counts cage profiles and clears or preserves containers by version") {
    constexpr BlockPos cage{0, 65, 1}, box{2, 65, 1};
    for (auto version : versions) {
        Paired pair(version);
        const bool modern = pair.bundle.protocol == 772;
        auto first = line(cage, cage, registry_block("spawner"));
        first.fill = false;
        first.spawner = PassiveSpawner{AnimalSpecies::pig};
        auto second = first;
        second.spawner->species = AnimalSpecies::cow;
        auto chest = line(box, box, blocks::chest());
        chest.fill = false;
        pair.run({ticket(1, {0, 0}, 0), objective()});
        auto saved = pair.run({first, second, second, chest, insert(box, 0, items::apple, 4), chest});
        pair.result(0, PlacementStatus::placed, 1);
        pair.result(1, modern ? PlacementStatus::placed : PlacementStatus::unchanged, modern ? 1 : 0);
        pair.result(2, PlacementStatus::unchanged);
        pair.result(3, PlacementStatus::placed, 1);
        pair.result(4, PlacementStatus::unchanged);
        const auto* profile = block_entity_at(saved, cage);
        const auto* contents = block_entity_at(saved, box);
        require(profile && profile->spawner == (modern ? second.spawner : first.spawner), "same-state cage update");
        require(contents && contents->slots[0].count == (modern ? 4 : 0) && saved.overworld().entities.empty(),
                "same-kind operator placement never spills a stack");
        pair.restart(saved);
        auto replace = pair.run({line(box, box)});
        pair.result(0, PlacementStatus::placed, 1);
        require(!block_entity_at(replace, box) && replace.overworld().entities.empty(), "replacement suppresses drops");
    }
}
CIRCUIT_TEST("stored placements count each powered observer transition and repeated unsupported blocks") {
    constexpr BlockPos origin{4, 60, 4}, dust{8, 62, 4}, rail{10, 62, 4};
    for (auto version : versions) {
        Paired pair(version);
        pair.run({ticket(1, {0, 0}, 0), objective()});
        auto observer = line(origin, origin, blocks::observer(Direction::south, true));
        auto wire = line(dust, dust, blocks::wire());
        auto track = line(rail, rail, blocks::rail());
        observer.fill = wire.fill = track.fill = false;
        const auto state = pair.run({observer, observer, observer, wire, wire, track});
        pair.result(0, PlacementStatus::placed, 1);
        pair.result(1, PlacementStatus::placed, 1);
        pair.result(2, PlacementStatus::unchanged);
        pair.result(3, PlacementStatus::placed, 1);
        pair.result(4, PlacementStatus::placed, 1);
        pair.result(5, PlacementStatus::placed, 1);
        scores(state, 1);
        require(state_at(state, origin) == blocks::observer(Direction::south, true), "second placement sets power");
    }
}

CIRCUIT_TEST("stored placements preserve or clear six inventories before changing facing and replacing blocks") {
    constexpr BlockPos p{4, 60, 4};
    constexpr auto north = Direction::north;
    constexpr auto variants = std::array{blocks::chest(north), blocks::barrel(north),
        blocks::furnace(blocks::FurnaceKind::furnace, north), blocks::hopper(),
        blocks::dispenser(north), blocks::shulker_box(Direction::up)};
    for (auto version : versions) {
        Paired pair(version);
        pair.run({ticket(1, {0, 0}, 0), objective()});
        for (std::size_t i = 0; i < variants.size(); ++i) {
            const auto n = static_cast<std::uint8_t>(3 + i);
            auto box = line(p, p, variants[i]);
            auto rotated = line(p, p, variants[i].with_facing(Direction::south));
            box.fill = rotated.fill = false;
            const auto same = pair.run({box, insert(p, 0, items::apple, n), box});
            pair.result(0, PlacementStatus::placed, 1);
            pair.result(1, PlacementStatus::unchanged);
            const auto expected = pair.bundle.protocol == 772 ? n : 0;
            const auto contents = [&](const WorldDump& state) {
                const auto* data = block_entity_at(state, p);
                require(data && !data->slots.empty() && data->slots[0].count == expected &&
                        state.overworld().entities.empty(), "inventory policy and no dropped stacks");
            };
            contents(same);
            const auto changed = pair.run({rotated});
            pair.result(0, PlacementStatus::placed, 1);
            contents(changed);
            const auto replaced = pair.run({line(p, p, blocks::glass())});
            pair.result(0, PlacementStatus::placed, 1);
            require(!block_entity_at(replaced, p) && replaced.overworld().entities.empty(),
                    "stored replacement suppresses old inventory drops");
        }
    }
}
CIRCUIT_TEST("conditional fill counts feed later edits after bounded preflight of every possible outcome") {
    using enum StoreWhen;
    constexpr BlockPos from{34, -40, 1}, to{36, -40, 1};
    auto paint = line(from, to);
    paint.stores.push_back({false, StorePath{"demo:state", "raw", StoreNumber::byte_, 1.}});
    paint.stores.push_back({false, StorePath{"demo:state", "sum", StoreNumber::byte_, 1.}, changed, 9});
    const auto project = [](const StorePath& path, const StorageValue& prior, std::int32_t n, bool)
            -> std::optional<NumberWrite> {
        require(path.path != "unreachable", "check the product bound before invoking any writer");
        if (path.path == "sum" || path.path == "filtered") {
            if (prior.bytes().size() != 7) return {};
            const auto earlier = std::to_integer<int>(prior.bytes()[5]);
            if (path.path == "filtered" && earlier == 1) return {};
            n += earlier;
        }
        if (!std::in_range<std::uint8_t>(n)) return {};
        const std::array bytes{std::byte{10}, std::byte{1}, std::byte{}, std::byte{1},
                               std::byte{'v'}, static_cast<std::byte>(n), std::byte{}};
        return NumberWrite{StorageValue::read(bytes).value()};
    };
    for (auto version : versions) {
        Paired pair(version);
        pair.options.store_number = project;
        pair.open(pair.strict->dump());
        // An attached exterior observer rules out a prepared fill.
        // The complete range of possible counts must remain affordable.
        pair.run({ticket(1, chunk_of(from), 0), objective()});
        const auto initial = pair.run({SetBlock{from, blocks::stone().raw(), {}, true},
                  SetBlock{{36, -40, 0}, blocks::observer(Direction::south).raw(), {}, true}});
        require(state_at(initial, from) == blocks::stone() &&
                state_at(initial, {from.x + 1, from.y, from.z}) == blocks::air() && state_at(initial, to) == blocks::air(),
                "place the first of three cells after the load ticket becomes effective");
        require(state_at(initial, {36, -40, 0}).is(BlockType::observer), "a live neighbor forces the general case");
        auto invalid = paint;
        std::get<StorePath>(invalid.stores.back().target).path = "filtered";
        const auto rejected = pair.run({invalid});
        pair.result(0, PlacementStatus::capacity);
        require(state_at(rejected, to) == blocks::air() && rejected.command_storage.image().empty(),
                "valid zero and full drafts cannot hide an invalid intermediate projection");
        const auto frozen = pair.prefix({paint});
        require(frozen.placements.size() == 1, "one frozen mixed count");
        const auto& result = frozen.placements.front().result;
        require(result.matches(paint) && result.changed == 2 && result.storage.size() == 2 &&
                result.storage[0] && result.storage[0]->saved.bytes()[5] == std::byte{2} &&
                result.storage[1] && result.storage[1]->saved.bytes()[5] == std::byte{11},
                "the selected projection reads its own earlier assignment");
        const auto active = pair.run();
        scores(active, 2);
        require(active.command_storage.image().front().value.bytes()[5] == std::byte{11}, "last write wins");
        pair.restart(active);
        const auto repeated = pair.run({paint});
        pair.result(0, PlacementStatus::unchanged);
        scores(repeated, 0);
        require(repeated.command_storage.image().front().value.bytes()[5] == std::byte{}, "zero bypasses the edit");

        auto large = paint;
        large.state = blocks::glass().raw();
        large.to = {44, -40, 3};
        std::get<StorePath>(large.stores[2].target).path = "unreachable";
        const auto refused = pair.run({large});
        pair.result(0, PlacementStatus::capacity);
        require(state_at(refused, from) == blocks::stone() && state_at(refused, large.to) == blocks::air() &&
                refused.command_storage == repeated.command_storage, "33 times two exceeds the projection budget");
        auto limit = paint;
        limit.state = blocks::glass().raw();
        limit.to = {41, -40, 4};
        const auto exact = pair.run({limit});
        pair.result(0, PlacementStatus::placed, 32);
        scores(exact, 32);
        require(exact.command_storage.image().front().value.bytes()[5] == std::byte{41},
                "32 times two fits the projection budget");
    }
}

CIRCUIT_TEST("prepared inert fills preserve reversed order, old ticks, dirty marks and storage counts") {
    constexpr BlockPos from{46, -40, 11}, to{34, -40, 1};
    auto paint = line(from, to);
    paint.stores.push_back({false, StorePath{"demo:state", "slot", StoreNumber::byte_, 1.}});
    auto conditional = paint;
    conditional.stores[1].success = false;
    conditional.stores[1].when = StoreWhen::changed;
    conditional.stores[1].constant = 1;
    conditional.stores.push_back({false, std::vector<ScoreKey>{{"ok", "total"}}, StoreWhen::unchanged, 0});
    const auto project = [](const StorePath&, const StorageValue&, std::int32_t n, bool)
            -> std::optional<NumberWrite> {
        if (!std::in_range<std::uint8_t>(n)) return {};
        const std::array bytes{std::byte{10}, std::byte{1}, std::byte{}, std::byte{1},
                               std::byte{'v'}, static_cast<std::byte>(n), std::byte{}};
        return NumberWrite{StorageValue::read(bytes).value()};
    };
    for (auto version : versions) {
        Paired baseline(version), planned(version);
        for (auto* pair : {&baseline, &planned}) {
            pair->options.store_number = project;
            pair->open(pair->strict->dump());
            pair->run({ticket(1, chunk_of(from), 0), objective()});
            pair->run({SetBlock{to, blocks::observer(Direction::west).raw(), {}, true},
                       SetBlock{to, blocks::stone().raw(), {}, true},
                       SetBlock{from, blocks::stone().raw(), {}, true},
                       SetBlock{{40, -40, 5}, blocks::glass().raw(), {}, true}});
        }
        require(conditional.volume() == 143, "the raw count would exceed an exhaustive projection");
        for (auto expected : {141, 0}) {
            const auto direct = baseline.run({paint});
            const auto prepared = planned.run({conditional});
            require(direct == prepared && baseline.strict->trace() == planned.strict->trace() &&
                    baseline.strict->events() == planned.strict->events() &&
                    baseline.strict->changes() == planned.strict->changes() &&
                    baseline.strict->persistence() == planned.strict->persistence(),
                    "ordinary and prepared execution publish the same changes and event order");
            scores(prepared, expected);
            const auto& documents = prepared.command_storage.image();
            require(documents.size() == 1 && documents.front().value.bytes().size() == 7 &&
                    std::to_integer<int>(documents.front().value.bytes()[5]) == expected,
                    "the storage count includes only actual replacements");
        }
        require(baseline.run() == planned.run(), "pending observer ticks remain equivalent");
    }
}

CIRCUIT_TEST("conditional placements apply exactly one arm across prefixes, checkpoint and offline replay") {
    constexpr BlockPos from{34, -60, 1}, to{36, -60, 1};
    using enum StoreWhen;
    auto paint = line(from, to);
    const auto returned = std::vector<ScoreKey>{{"answer", "total"}};
    paint.stores.push_back({false, returned, changed, 55});
    paint.stores.push_back({false, returned, unchanged, 21});
    paint.stores.push_back({false, StorePath{"demo:state", "slot", StoreNumber::byte_, 1.}, changed, 9});
    paint.stores.push_back({false, StorePath{"demo:state", "slot", StoreNumber::byte_, 1.}, unchanged, 7});
    // Inject one bounded field writer. The session tests use the full
    // path engine, which is not a dependency of the storage test target.
    const auto byte = [](const StorePath& path, const StorageValue&, std::int32_t value, bool)
            -> std::optional<NumberWrite> {
        if (path.path != "slot" || !std::in_range<std::uint8_t>(value)) return {};
        const std::array bytes{std::byte{10}, std::byte{1}, std::byte{}, std::byte{1},
                               std::byte{'v'}, static_cast<std::byte>(value), std::byte{}};
        return NumberWrite{StorageValue::read(bytes).value()};
    };
    const auto check = [&](const WorldDump& image, int count, int answer, std::byte saved) {
        scores(image, count);
        const auto board = Scoreboard::restore(image.scores.image());
        const auto& entries = image.command_storage.image();
        require(board && board->get({"answer", "total"}) == answer && entries.size() == 1 &&
                entries.front().id == "demo:state" && entries.front().value.bytes().size() == 7 &&
                entries.front().value.bytes()[5] == saved, "one committed score and one storage field");
    };
    for (auto version : versions) {
        Paired pair(version);
        pair.options.store_number = byte;
        pair.open(pair.strict->dump());
        pair.run({ticket(1, chunk_of(from), 0), objective()});
        const auto initial = pair.run({SetBlock{from, blocks::stone().raw(), {}, true}});
        require(state_at(initial, from) == blocks::stone() &&
                state_at(initial, {from.x + 1, from.y, from.z}) == blocks::air() && state_at(initial, to) == blocks::air(),
                "place the first of three cells after the load ticket becomes effective");
        const auto first = pair.prefix({paint});
        require(first.placements.size() == 1 && first.placements.front().result.changed == 2 &&
                first.placements.front().result.matches(paint) && first.placements.front().result.storage[0] &&
                !first.placements.front().result.storage[1], "an interior count selects the positive arm");
        auto forged = first.placements.front().result;
        forged.storage[1] = forged.storage[0];
        require(!forged.matches(paint), "a receipt cannot project the dormant arm");
        const auto active = pair.run();
        pair.result(0, PlacementStatus::placed, 2);
        check(active, 2, 55, std::byte{9});
        pair.restart(active);
        const auto unchanged_image = pair.run({paint});
        pair.result(0, PlacementStatus::unchanged);
        check(unchanged_image, 0, 21, std::byte{7});
        pair.restart(unchanged_image);
        auto invalid = paint;
        invalid.state = blocks::glass().raw();
        std::get<StorePath>(invalid.stores.back().target).path = "unsupported";
        const auto rejected = pair.run({invalid});
        pair.result(0, PlacementStatus::capacity);
        require(state_at(rejected, from) == blocks::stone() && state_at(rejected, to) == blocks::stone(),
                "reject an unrepresentable second arm before touching either endpoint");
        check(rejected, 0, 21, std::byte{7});
        auto far = paint;
        far.from = far.to = {16000, -60, 12};
        const auto miss = pair.run({far});
        pair.result(0, PlacementStatus::unloaded);
        check(miss, 0, 21, std::byte{7});
    }
}

} // namespace
