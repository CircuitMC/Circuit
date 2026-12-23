// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/gameplay/items.hpp>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
constexpr auto ow = DimensionId::overworld;
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};

WorldDump initial() {
    WorldDump state;
    state.entity_namespace = circuit::entity::Uuid{11, 79};
    state.next_entity_id = 1;
    return state;
}

CIRCUIT_TEST("unusable item command stacks replay their rejection without creating an entity") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        auto engine = restore_engine(bundle, 7, initial());
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 1)}));
        const auto state = engine->dump();
        auto control = restore_engine(bundle, 7, state);
        control->advance({});
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, &state);
        const auto commands = admit({
            SpawnItem{{5, 6, 7}, {}, {items::oak_boat, 2}, 0, 0, true},
            SpawnItem{{5, 6, 7}, {}, {items::bucket, 17}, 0, 0, true}});
        const TickInput tick{2, commands};
        const auto replay = decode_tick_input(encode_tick_input(tick)).value();
        require(replay == tick, "the stack limit is checked against the loaded registry");
        engine->advance(commands);
        oracle->advance(replay.commands);
        require(engine->dump() == control->dump() && engine->persistence() == control->persistence(),
                "a rejected command changes neither world nor identity allocation");
        require(engine->dump() == oracle->dump() && engine->trace() == oracle->trace(), "same replay and errors");
        const auto rejected = of_kind(engine->trace(), TraceKind::command_rejected);
        require(rejected.size() == commands.size(), "one rejection per unusable item");
        for (std::size_t i = 0; i < rejected.size(); ++i)
            require(rejected[i].a == commands[i].admission &&
                    rejected[i].b == static_cast<std::uint64_t>(ErrorCode::invalid_argument),
                    "the rejection retains admission and error");
    }
}

CIRCUIT_TEST("command item contacts retain version-specific fire and water ordering after a restore") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        const bool legacy = bundle.protocol == 769;
        const auto registered = [&](std::string_view name) {
            const auto index = registry::find_block(bundle.schema.content_release, name).value();
            return BlockState::registered(registry::block(index).default_state);
        };
        const BlockPos cell{8, -60, 8};
        const auto fire = registered("fire");
        const auto water = blocks::water_source();
        for (auto first : {blocks::air(), fire, lava_source()}) for (bool immune : {false, true}) {
            const auto type = immune ? items::by_name("minecraft:netherite_ingot").value() : items::stone;
            Admissions admit;
            auto state = initial();
            auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, &state);
            const auto step = [&](std::vector<CommandBody> commands) {
                auto strict = restore_engine(bundle, 7, state);
                auto batch = admit(std::move(commands));
                strict->advance(batch);
                oracle->advance(batch);
                state = strict->dump();
                require(state == oracle->dump() && strict->trace() == oracle->trace() &&
                        strict->persistence() == oracle->persistence(), "same contacts after restoring");
                require(of_kind(strict->trace(), TraceKind::command_rejected).empty(), "media and drop accepted");
            };
            step({ticket(1, {}, 0)});
            step({place({8, -61, 8}, registered("netherrack")), place({7, -60, 8}, blocks::stone()),
                  place({9, -60, 8}, blocks::stone()), place({8, -60, 7}, blocks::stone()),
                  place({8, -60, 9}, blocks::stone()), place(cell, first),
                  SpawnItem{{8.5, -59.75, 8.5}, {}, {type, 1}, 10000, 0, true}});
            const auto expect = [&](int age, int hp, int burning) {
                const auto& all = state.overworld().entities;
                require(all.size() == 1, "one surviving command item");
                const auto& e = all.front();
                require(e.command_summoned_item() && e.item().age == age && e.item().pickup_delay == 10000 - age &&
                        e.item().health == hp && e.item().fire == burning, "contact state and age");
            };
            const auto health = legacy ? 0 : 5;
            if (first == blocks::air()) {
                expect(1, health, legacy ? -1 : 0);
                step({place(cell, water)});
                expect(2, health, 0);
                step({place(cell, blocks::air())});
                expect(3, health, legacy ? -1 : 0);
            } else if (immune) {
                expect(1, health, 0);
                step({});
                expect(2, health, 0);
            } else if (first == lava_source()) {
                expect(1, legacy ? 0 : 1, legacy ? 0 : 300);
                step({});
                require(state.overworld().entities.empty(), "second active lava contact removes the drop");
            } else if (legacy) {
                require(state.overworld().entities.empty(), "legacy item starts at zero health");
            } else {
                expect(1, 4, 160);
                step({place(cell, water)});
                expect(2, 3, 0);
            }
        }
    }
}

CIRCUIT_TEST("command item restoration needs a player world and a generated host") {
    WorldDump state;
    state.entity_namespace = circuit::entity::Uuid{15, 4};
    state.next_entity_id = 2;
    auto& level = state.level(ow);
    level.chunks.push_back({{0, 0}, 1, ChunkLevel::unloaded, 34, 34});
    auto& item = level.entities.emplace_back();
    item.uuid = {15, 7};
    item.id = {1};
    item.position = {15.5, 0, 1};
    item.item().stack = {items::stone, 1};
    item.item().health = 0;
    auto old = state;
    item.item().command_summon = true;
    require(digest(state) != digest(old) && runtime::persistence_between(old, state) ==
            runtime::PersistenceChanges{false, {}, {{ow, {0, 0}}}}, "origin alone dirties the host");
    for (auto version : versions) for (auto rules : {identity_rules, player_rules}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, rules);
        for (const auto& make : {runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            for (int mode = 0; mode < 4; ++mode) {
                auto world = mode == 0 ? old : state;
                auto& e = world.level(ow).entities.front();
                if (mode == 2) e.position.x = 16.25;
                if (mode == 3) e.velocity.z = std::numeric_limits<double>::infinity();
                const bool expected = mode == 0 || (mode == 1 && rules == player_rules);
                bool accepted = true;
                try { (void)make(bundle, 7, {}, &world); }
                catch (const std::invalid_argument&) { accepted = false; }
                require(accepted == expected, "validate explicit provenance before state restoration");
            }
        }
    }
}

CIRCUIT_TEST("item rotation distinguishes signed zeros in storage without extra numeric changes") {
    WorldDump a;
    auto& e = a.level(ow).entities.emplace_back();
    e.id = {1};
    e.item().stack = {items::stone, 1};
    e.position = {-0.25, 8, 2};
    for (auto axes : {ItemRotation{-0.0f, 0}, ItemRotation{0, -0.0f}, ItemRotation{0, 0.25f}}) {
        auto b = a;
        b.level(ow).entities.front().item().rotation = axes;
        require(digest(a) != digest(b), "both signs and axes enter the digest");
        require(runtime::changes_between(a, b).entities.empty() == (axes == ItemRotation{}), "numeric feed");
        require(runtime::persistence_between(a, b) == runtime::PersistenceChanges{false, {}, {{ow, {-1, 0}}}},
                "rotated drop dirties its owning column");
    }
}

CIRCUIT_TEST("item rotation follows the persistent drop across a column and logical rekey") {
    for (auto id : versions) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, identity_rules);
        auto engine = restore_engine(bundle, 7, initial());
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 1)}));
        engine->advance(admit({SpawnItem{{15.5, 20, 2}, {}, {items::stone, 1}}}));
        auto state = engine->dump();
        auto& e = state.level(ow).entities.at(0);
        e.item().rotation = {-0.0f, 9.125f};
        e.velocity.x = 1;
        const auto uuid = e.uuid;
        const auto bits = e.item().rotation.bits();
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, &state);
        const auto step = [&](std::vector<CommandBody> batch) {
            engine = restore_engine(bundle, 7, state);
            const auto input = admit(std::move(batch));
            engine->advance(input);
            oracle->advance(input);
            state = engine->dump();
            require(state == oracle->dump() && engine->persistence() == oracle->persistence() && engine->trace() == oracle->trace(),
                    "restored strict follows uninterrupted reference");
            const auto& survivor = state.overworld().entities.at(0);
            require(survivor.uuid == uuid && survivor.item().rotation.bits() == bits, "same drop and exact angles");
        };
        step({});
        require(state.overworld().entities.front().position.x >= 16, "crossed the column edge");
        step({RemoveTicket{1}});
        step({ticket(2, {1, 0}, 0)});
        step({});
        require(state.overworld().entities.front().id == EntityId{2}, "logical id was replaced on reload");
    }
}

CIRCUIT_TEST("a cross-column item merge retains only the receiving thrower through reverse reload") {
    // Frozen official drops were placed across X = 192. A larger
    // anonymous stack never acquires the source of a smaller one.
    struct Pair {
        std::uint8_t left, right;
        unsigned a, b, owner_a, owner_b;
    };
    constexpr Pair cases[]{
        {1, 3, 4, 5, 0, 0}, {3, 1, 4, 5, 0, 0}, {2, 2, 4, 5, 0, 0},
        {3, 2, 0, 5, 0, 0}, {1, 4, 4, 0, 0, 0}, {2, 3, 4, 5, 4, 4},
        {1, 3, 4, 4, 4, 5}, {4, 1, 4, 4, 4, 0}, {40, 39, 4, 5, 0, 0},
        {33, 31, 4, 5, 0, 0}, {1, 1, 5, 4, 0, 0}, {5, 1, 99, 5, 0, 0}
    };
    for (const auto id : versions) for (const auto& pair : cases) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        auto engine = restore_engine(bundle, 7, initial());
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 1)}));
        engine->advance(admit({SpawnItem{{15.832, 32, 4}, {}, {items::stone, pair.left}, 13, 0, true, true},
                               SpawnItem{{16.168, 32, 4}, {}, {items::stone, pair.right}, 27, 0, true, true}}));
        auto start = engine->dump();
        auto& drops = start.level(ow).entities;
        require(drops.size() == 2, "both items exist before the first merge");
        const auto set = [&](std::size_t index, unsigned actor, unsigned recipient) {
            auto& e = drops.at(index);
            if (actor) require(e.set_item_thrower(circuit::entity::Uuid{13, actor}), "thrower");
            if (recipient) require(e.set_item_owner(PlayerKey{13, recipient}), "recipient");
        };
        set(0, pair.a, pair.owner_a);
        set(1, pair.b, pair.owner_b);
        engine = restore_engine(bundle, 7, start);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, &start);
        const auto step = [&](std::vector<CommandBody> commands) {
            const auto input = admit(std::move(commands));
            engine->advance(input);
            oracle->advance(input);
            require(engine->dump() == oracle->dump() && engine->trace() == oracle->trace() &&
                    engine->persistence() == oracle->persistence(), "same cold and active merge history");
        };
        step({RemoveTicket{1}});
        engine = restore_engine(bundle, 7, engine->dump());
        step({ticket(2, {1, 0}, 0)});
        step({ticket(3, {}, 0)});
        for (int i = 0; i < 41; ++i) step({});
        const auto saved = engine->dump();
        const auto& survivors = saved.overworld().entities;
        const bool merge = pair.left + pair.right <= 64 && pair.owner_a == pair.owner_b;
        require(survivors.size() == (merge ? 1u : 2u), "only recipient and capacity constrain merging");
        for (const auto& e : survivors) {
            const auto& held = e.uuid == drops[0].uuid ? drops[0] : drops[1];
            require(e.uuid == held.uuid && e.item_thrower() == held.item_thrower() && e.item_owner() == held.item_owner(),
                    "retain the receiving actor, including an absent source");
            if (merge) require(e.item().stack.count == pair.left + pair.right &&
                               held.item().stack.count == std::max(pair.left, pair.right), "larger receives the whole item");
            else require(e.item().stack == held.item().stack, "a rejected merge keeps both counts");
        }
    }
}

CIRCUIT_TEST("item rotation survives a merge on the retained entity for both stack orders and ties") {
    for (auto id : versions) for (std::uint8_t count : {1, 2, 3}) for (bool summoned : {false, true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, summoned ? player_rules : identity_rules);
        auto engine = restore_engine(bundle, 7, initial());
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 0)}));
        const Vec3 p{4, 32, 4};
        engine->advance(admit({SpawnItem{p, {}, {items::stone, count}, 0, 0, summoned},
                               SpawnItem{p, {}, {items::stone, 2}}}));
        auto start = engine->dump();
        auto& items = start.level(ow).entities;
        items.at(0).item().rotation = {20, 3};
        items.at(1).item().rotation = {-30, 5};
        // On the merge tick the first drop falls more than its height.
        // The second catches up and joins the first in the equal-size case.
        const auto& kept = items[count >= 2 ? 0 : 1];
        engine = restore_engine(bundle, 7, start);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, &start);
        for (int t = 0; t < 40; ++t) {
            engine->advance({});
            oracle->advance({});
            const auto state = engine->dump();
            require(state == oracle->dump() && engine->trace() == oracle->trace(), "same merge history");
            if (state.overworld().entities.size() != 1) continue;
            const auto& survivor = state.overworld().entities.front();
            require(survivor.uuid == kept.uuid && survivor.item().rotation == kept.item().rotation &&
                    survivor.item().stack.count == count + 2 && survivor.command_summoned_item() == kept.command_summoned_item(),
                    "surviving entity keeps both angles and its origin");
            break;
        }
        require(engine->dump().overworld().entities.size() == 1, "one merged drop");
    }
}
} // namespace
