// SPDX-License-Identifier: AGPL-3.0-only
// The strict runtime publishes a tick from the columns it touched. These
// cases hold the result to the projections of full dumps and to the oracle,
// and show that a mutation without its mark does not go unnoticed.
#include "../../src/runtime/strict_world.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>
#include <random>

namespace {
using namespace circuit::test;
using circuit::runtime::ChangeFeed;
using circuit::runtime::Engine;
using circuit::runtime::changes_between;
using circuit::runtime::persistence_between;
using circuit::runtime::detail::ColumnStore;
using circuit::runtime::detail::Published;
using circuit::runtime::detail::StrictWorld;
constexpr auto surface = DimensionId::overworld;
constexpr auto nether = DimensionId::the_nether;
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};

template <class F>
bool refused(F operation) {
    try { operation(); }
    catch (const std::logic_error& e) { return std::string_view(e.what()).contains("missed dirty mark"); }
    return false;
}

// One column with a chest, an item, a pending tick and a turn-off.
WorldDump furnished(const VersionBundle& bundle, bool loaded) {
    auto run = circuit::oracle::oracle_engine_factory()(bundle, 3, {}, nullptr);
    Admissions admit;
    run->advance(admit({ticket(1, {0, 0}, 0)}));
    run->advance(admit({place({1, 0, 1}, blocks::stone()), place({2, 0, 1}, blocks::chest()),
                        SpawnItem{{1.5, 1, 1.5}, {}, {1, 1}, 32767, -32768}}));
    if (!loaded) run->advance(admit({RemoveTicket{1}}));
    auto state = run->dump();
    auto& l = state.level(surface);
    l.ticks.push_back({TickList::block, {{1, 0, 1}, BlockType::repeater, state.time + 100, 0, l.next_suborder++}});
    l.turn_offs.emplace_back(BlockPos{1, 0, 1}, state.time);
    return state;
}

CIRCUIT_TEST("a column changed without its dirty mark is caught by the audit and by the full projections") {
    const auto& bundle = **BundleRegistry::select_for_simulation("java-1.21.8");
    const auto shape = bundle.shape(surface);
    using Edit = void (*)(ColumnStore::Payload&);
    const Edit edits[] = {
        [](auto& data) { data.entities.front()->position.y += 1; },
        [](auto& data) { data.entities.clear(); },
        [](auto& data) { data.block_entities.front().second->slots.front() = {2, 3}; },
        [](auto& data) { data.ticks[0].front().priority = 1; },
        [](auto& data) { data.turn_offs.clear(); },
    };
    for (const bool loaded : {true, false}) {
        const auto before = furnished(bundle, loaded);
        for (const auto edit : edits) {
            const auto run = [&](bool audit, bool mark) {
                ColumnStore store(shape, before.level(surface));
                store.track(before.time, audit);
                if (mark) store.touch({0, 0});
                edit(*store.payload({0, 0}));
                Published out;
                store.begin_tick();
                store.publish(before.time, out);
                auto after = before;
                after.level(surface) = {};
                store.append_to(after.level(surface), before.time);
                canonicalize(after);
                const auto feed = changes_between(before, after);
                const auto dirty = persistence_between(before, after);
                require(dirty.columns.size() == 1, "the full projection sees every edit");
                return out.dirty.columns == dirty.columns && out.feed.entities == feed.entities &&
                       out.feed.block_entities == feed.block_entities && out.feed.blocks == feed.blocks;
            };
            require(run(true, true) && run(false, true), "a marked edit is published");
            require(!run(false, false), "an unmarked edit differs from the full projection");
            require(refused([&] { (void)run(true, false); }), "the audit refuses an unmarked edit");
        }
    }
}

CIRCUIT_TEST("publishing a hopper clock retains independent slots and the start of a piston move") {
    ColumnStore store({-64, 384});
    const BlockPos hopper{5, 0, 1}, piston{3, 0, 1};
    const auto drop = [] {};
    store.set_levels({}, {31, 31}, 1, drop);
    store.write(hopper, blocks::hopper(), drop);
    auto& entries = store.ensure_payload({}).block_entities;
    auto& clock = *entries.emplace_back(hopper, std::make_unique<BlockEntity>()).second;
    clock.kind = BlockType::hopper;
    clock.slots.resize(5);
    clock.slots[0] = {1, 2};
    store.track(1, true);
    const auto publish = [&](Tick tick, std::size_t changes, BlockState before) {
        Published out;
        store.publish(tick, out);
        require(out.feed.block_entities.size() == changes && out.dirty.columns.size() == (changes ? 1u : 0u),
                "the feed and persistence follow the live changes");
        ColumnStore start({-64, 384});
        start.share_start({}, store);
        require(start.section(piston)->at(section_local_index(piston)) == before, "blocks before the tick");
    };
    store.touch({});
    clock.ticked = 2;
    publish(2, 1, blocks::air());
    store.touch({});
    --clock.slots[0].count;
    publish(3, 1, blocks::air());
    const auto moving = blocks::moving_piston(Direction::east, false);
    store.write(piston, moving, drop);
    auto& motion = *entries.emplace_back(piston, std::make_unique<BlockEntity>()).second;
    motion.kind = BlockType::moving_piston;
    motion.motion = 4;
    ++clock.ticked;
    publish(4, 2, blocks::air());
    require(!store.start_piston(piston), "new piston has no earlier motion");
    store.touch({});
    motion.motion = 5;
    publish(5, 1, moving);
    require(store.start_piston(piston) == 4, "motion changed without a section edit");
    store.write(piston, blocks::air(), drop);
    entries.pop_back();
    publish(6, 1, moving);
    require(store.start_piston(piston) == 5, "removed piston remains visible at the start");
    publish(7, 0, blocks::air()); // audit the retained image
}

CIRCUIT_TEST("scheduled ticks and torch history keep their live order without saving permutations") {
    ColumnStore store({-64, 384});
    store.set_levels({}, {31, 31}, 1, [] {});
    for (int x = 0; x < 3; ++x)
        store.schedule(TickList::block, {{x, 0, 1}, BlockType::repeater, 80, 0, static_cast<std::uint64_t>(x)});
    auto& data = *store.payload({});
    data.turn_offs = {{{1, 1, 1}, 1}, {{2, 1, 1}, 1}};
    store.track(1, true);
    const auto publish = [&](Tick now, bool dirty) {
        Published out;
        store.publish(now, out);
        require(out.dirty.columns.size() == (dirty ? 1u : 0u), "only a change of contents needs saving");
        Published idle;
        store.publish(now + 1, idle); // the audit checks the exact stored order
        require(idle.dirty.columns.empty(), "the image is current");
    };
    store.touch({});
    std::swap(data.ticks[0][1], data.ticks[0][2]); // the head and drain order stay the same
    std::ranges::reverse(data.turn_offs);
    publish(2, false);
    store.touch({});
    data.turn_offs.front().second = 4;
    publish(4, true);
    store.touch({});
    data.ticks[0][1].due = 81;
    publish(6, true);
    store.schedule(TickList::fluid, {{4, 0, 1}, BlockType::water, 90, 0, 3});
    std::ranges::reverse(data.turn_offs);
    publish(8, true);
    const auto drained = store.drain(TickList::block, 80, 3);
    require(drained.size() == 2 && drained[0].suborder == 0 && drained[1].suborder == 1, "the live heap drains in order");
    publish(80, true);
}

CIRCUIT_TEST("an unloaded column changed before its dirty mark is refused by the audit") {
    const auto& bundle = **BundleRegistry::select_for_simulation("java-1.21.8");
    const auto before = furnished(bundle, false);
    ColumnStore store(bundle.shape(surface), before.level(surface));
    store.track(before.time, true);
    store.payload({0, 0})->entities.clear();
    require(refused([&] { store.touch({0, 0}); }), "the image is taken before the first change");
}

CIRCUIT_TEST("the audit also looks at the columns near players, whose age changes in every tick") {
    const auto& bundle = **BundleRegistry::select_for_simulation("java-1.21.8");
    const auto before = furnished(bundle, true);
    const auto run = [&](bool edit, bool mark) {
        ColumnStore store(bundle.shape(surface), before.level(surface));
        store.track(before.time, true);
        Published out;
        store.begin_tick();
        require(store.inhabit({0, 0}), "the column grows older");
        if (mark) store.touch({0, 0});
        if (edit) store.payload({0, 0})->entities.front()->position.y += 1;
        store.publish(before.time, out);
        require(out.dirty.columns == std::vector<ChunkKey>{{surface, {0, 0}}}, "an older column is written");
        return out.feed.entities.size();
    };
    require(run(false, false) == 0 && run(false, true) == 0, "age alone needs no mark");
    require(run(true, true) == 1, "a marked edit of an aged column is published");
    require(refused([&] { (void)run(true, false); }), "the audit refuses an unmarked edit of an aged column");
}

CIRCUIT_TEST("a missed dirty mark inside the strict world does not pass for a quiet tick") {
    const auto& bundle = **BundleRegistry::select_for_simulation("java-1.21.8");
    const auto before = furnished(bundle, false);
    StrictWorld world(bundle, 3, {}, &before);
    const auto start = world.dump();
    require(start == before, "restored state");
    world.level(surface).store.payload({0, 0})->entities.front()->position.y += 1;
    bool caught = false;
    try {
        world.advance({}, ChangeFeed{});
        const auto after = world.dump();
        caught = world.published.feed != changes_between(start, after) && world.published.dirty != persistence_between(start, after);
    } catch (const std::logic_error& e) {
        caught = std::string_view(e.what()).contains("missed dirty mark");
    }
    require(caught, "the mutation shows in the audit or against the full projection");
}

CIRCUIT_TEST("writes to a shared section leave its other owners alone") {
    using circuit::runtime::detail::Section;
    Section live;
    int drops = 0;
    const auto drop = [&] { ++drops; };
    for (std::uint32_t i = 0; i < 4096; ++i) live.restore_cell(i, blocks::stone());
    const auto image = live;
    require(live.shares(image) && live.view().words == image.view().words, "a copy shares the arrays");
    live.write(7, blocks::stone(), drop);
    require(!drops && live.shares(image), "writing the same state changes nothing");
    live.write(7, blocks::air(), drop);
    require(drops && !live.shares(image) && image.view().at(7) == blocks::stone() && live.view().at(7) == blocks::air(),
            "the first change separates them and drops the cursor");
    std::vector<std::pair<std::uint32_t, BlockState>> found;
    live.write(4095, blocks::lever(), drop);
    live.diff(image, [&](std::uint32_t i) { found.emplace_back(i, live.view().at(i)); });
    require(found == std::vector<std::pair<std::uint32_t, BlockState>>{{7, blocks::air()}, {4095, blocks::lever()}},
            "only the changed cells differ");
    drops = 0;
    live.write(8, blocks::air(), drop);
    require(!drops, "a private section keeps the cursor on a word write");
}

// Random edits, moving entities, pistons and tickets over a few columns of
// two levels. The strict engine must agree with the oracle and with the
// projections of its own dumps, also right after a restart.
CIRCUIT_TEST("published ticks equal the full projections across moves, loads, pistons, light and restarts") {
    for (auto version : versions) for (const std::uint32_t round : {1u, 2u, 3u}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        std::mt19937 random(round);
        const auto pick = [&](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
        circuit::runtime::EngineOptions options;
        if (round == 2) options.chunk_lifecycle = circuit::runtime::ChunkLifecycle::live;
        if (round == 3) options.overworld_floor_y = -1;
        auto strict = circuit::runtime::strict_engine_factory()(bundle, 11, options, nullptr);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 11, options, nullptr);
        Admissions admit;
        auto before = strict->dump();
        require(before == oracle->dump(), "the same start");
        const BlockState parts[] = {blocks::stone(), blocks::air(), blocks::redstone_block(), blocks::chest(), registry_block("sand"),
            blocks::piston(Direction::east), blocks::piston(Direction::up, true), registry_block("glowstone"), blocks::air()};
        std::uint64_t moved = 0, unloads = 0;
        for (int tick = 0; tick < 160; ++tick) {
            std::vector<CommandBody> bodies;
            if (tick == 0) append(bodies, {ticket(1, {0, 0}, 0), ticket(2, {1, 0}, 0)});
            // The third column comes and goes under the others' traffic.
            if (tick % 23 == 5) bodies.push_back(ticket(3, {2 + pick(2), 0}, 0));
            if (tick % 23 == 16) bodies.push_back(RemoveTicket{3});
            if (tick % 41 == 30) bodies.push_back(RemoveTicket{2});
            if (tick % 41 == 36) bodies.push_back(ticket(2, {1, 0}, 0));
            for (int i = pick(4); i--;)
                bodies.push_back(place({pick(32), pick(3), pick(16)}, parts[pick(std::size(parts))]));
            if (pick(3) == 0)
                bodies.push_back(SpawnItem{{pick(32) + .5, 3.5, pick(16) + .5}, {pick(5) * .2 - .4, .1, pick(5) * .2 - .4}, {1, 3}});
            const auto commands = admit(std::move(bodies), [&](std::size_t i) { return i % 5 == 4 ? nether : surface; });
            strict->advance(commands);
            oracle->advance(commands);
            const auto after = strict->dump();
            require(after == oracle->dump(), "state: " + first_difference(after, oracle->dump()));
            require(strict->trace() == oracle->trace(), "trace");
            require(strict->changes() == changes_between(before, after) && strict->changes() == oracle->changes(), "change feed");
            require(strict->persistence() == persistence_between(before, after) &&
                    strict->persistence() == oracle->persistence(), "persistence marks");
            // Later rounds first ask for light in the middle of the run. The
            // oracle solves it again for each column and tick, so ask rarely.
            const int column = pick(3) * 16;
            if (tick >= static_cast<int>(round) * 20 && tick % 16 == static_cast<int>(round))
                for (int i = 0; i < 40; ++i) {
                    const BlockPos at{column + pick(16), pick(6) - 1, pick(16)};
                    require(strict->light(surface, at) == oracle->light(surface, at), "start-of-tick light");
                }
            for (int i = 0; i < 20; ++i) {
                const BlockPos at{pick(48), pick(4), pick(16)};
                const auto a = strict->piston_motion_at_start(surface, at), b = oracle->piston_motion_at_start(surface, at);
                require(a.has_value() == b.has_value() && (!a || a->pack() == b->pack()), "start-of-tick piston");
            }
            for (int x = -1; x < 5 && tick >= static_cast<int>(round) * 20; ++x) {
                const auto record = [&](const WorldDump& state) {
                    const auto& chunks = state.level(surface).chunks;
                    const auto it = std::ranges::find(chunks, ChunkPos{x, 0}, &LevelDump::Chunk::pos);
                    return it == chunks.end() || it->level == ChunkLevel::unloaded ? std::nullopt : std::optional(it->generation);
                };
                const auto then = record(before), now = record(after);
                const auto view = strict->column({surface, {x, 0}});
                require(view.has_value() == now.has_value(), "column presence");
                if (view) require(view->generation == *now && view->light_tick.has_value() == (then == now) &&
                                  view->light.empty() != (then == now), "a sample of light from the start of the tick");
            }
            moved += of_kind(strict->trace(), TraceKind::entity_changed_chunk).size();
            unloads += of_kind(strict->trace(), TraceKind::chunk_unloaded).size();
            before = after;
            if (tick % 50 == 49) {
                strict = circuit::runtime::strict_engine_factory()(bundle, 11, options, &before);
                oracle = circuit::oracle::oracle_engine_factory()(bundle, 11, options, &before);
                require(strict->dump() == before, "restart");
            }
        }
        require(moved && unloads, "the run crosses borders and unloads columns");
    }
}

CIRCUIT_TEST("entity queries over any box keep id order and the bounds of a full scan") {
    for (auto version : versions) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        // A tick with a map and a player ends in that player's level, where
        // the context's queries then look.
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{4, 17};
        initial.next_entity_id = 1;
        initial.last_map_id = 0;
        initial.maps.emplace_back().id = 0;
        StrictWorld world(bundle, 3, {}, &initial);
        std::mt19937 random(5);
        const auto pick = [&](int low, int high) { return low + static_cast<int>(random() % static_cast<unsigned>(high - low + 1)); };
        std::vector<CommandBody> bodies{ticket(1, {0, 0}, 0), ticket(2, {4, 0}, 0), PlayerPresence{{1, 2}, {8, 300, 8}, true}};
        for (int i = 0; i < 60; ++i) {
            SpawnItem item{{pick(-32, 95) + .5, double(pick(0, 80)), pick(-32, 47) + .5}, {}, {static_cast<std::uint16_t>(1 + i), 1}, 32767, -32768};
            bodies.push_back(item);
        }
        for (int i = 0; i < 12; ++i) {
            SpawnResident body;
            body.position = {pick(-32, 95) + .5, double(pick(0, 80)), pick(-32, 47) + .5};
            bodies.push_back(body);
        }
        Admissions admit;
        world.advance(admit({bodies.begin(), bodies.begin() + 3}), ChangeFeed{});
        world.advance(admit({bodies.begin() + 3, bodies.end()}), ChangeFeed{});
        world.advance(admit({RemoveTicket{2}}), ChangeFeed{});
        const auto state = world.dump();
        require(state.level(surface).entities.size() > 20, "enough entities");
        RuleContext& ctx = world;
        require(ctx.dimension() == surface, "queries look into the player's level");
        std::size_t hits = 0, residents = 0;
        const auto check = [&](BlockPos low, BlockPos high) {
            std::vector<EntityId> expected, villagers;
            for (const auto& e : state.level(surface).entities) {
                const auto p = block_of(e.position);
                const auto& chunks = state.level(surface).chunks;
                const auto c = std::ranges::find(chunks, chunk_of(p), &LevelDump::Chunk::pos);
                if (e.returns || c == chunks.end() || c->level == ChunkLevel::unloaded) continue;
                if (p.x >= low.x && p.x <= high.x && p.y >= low.y && p.y <= high.y && p.z >= low.z && p.z <= high.z)
                    (e.kind == EntityKind::villager ? villagers : expected).push_back(e.id);
            }
            hits += expected.size();
            residents += villagers.size();
            require(ctx.villagers_in_cells(low, high) == villagers, "the villagers among them");
            require(ctx.RuleContext::villagers_in_cells(low, high) == villagers, "also without an index");
            expected.insert(expected.end(), villagers.begin(), villagers.end());
            std::ranges::sort(expected);
            require(ctx.entities_in_cells(low, high) == expected, "the same entities in id order");
        };
        for (int i = 0; i < 400; ++i) {
            const BlockPos low{pick(-50, 90), pick(-70, 80), pick(-50, 50)};
            const int size = i % 2 ? 6 : 70;
            check(low, {low.x + pick(-1, size), low.y + pick(-1, size), low.z + pick(-1, size)});
        }
        constexpr auto far = 30'000'000;
        check({-far, -far, -far}, {far, far, far});
        require(hits > 100 && residents > 20, "the boxes meet entities");
    }
}
} // namespace
