// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};
constexpr auto ow = DimensionId::overworld;
constexpr BlockPos hopper{5, 3, 5};
constexpr AddTicket loading{1, {}, 0, TicketType::player_loading};

struct Replay {
    const VersionBundle& bundle;
    std::unique_ptr<runtime::Engine> strict, oracle;
    Admissions admit;

    explicit Replay(const VersionBundle& b) : bundle(b) {
        WorldDump state;
        if (persistent_rules(b.rules->id)) state.entity_namespace = circuit::entity::Uuid{53, 19};
        state.next_entity_id = 1;
        open(state);
    }

    void open(const WorldDump& state) {
        strict = runtime::strict_engine_factory()(bundle, 7, {}, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, &state);
        require(strict->dump() == oracle->dump(), "same restored state");
    }

    WorldDump step(std::vector<CommandBody> input = {}) {
        const auto commands = admit(std::move(input));
        strict->advance(commands);
        oracle->advance(commands);
        const auto state = strict->dump();
        require(state == oracle->dump() && digest(state) == digest(oracle->dump()) &&
                strict->trace() == oracle->trace() && strict->changes() == oracle->changes() &&
                strict->events() == oracle->events() && strict->persistence() == oracle->persistence(),
                "both schedulers agree including dirty columns");
        return state;
    }
};

void timer(const WorldDump& state, BlockPos pos, int expected, Tick ticked) {
    const auto* be = block_entity_at(state, pos);
    require(be && be->cooldown == expected && be->ticked == ticked, "cooldown and last tick");
}

CIRCUIT_TEST("dense hopper columns keep the replacement inventory across restore") {
    for (auto version : versions) {
        Replay run(**BundleRegistry::select_for_replay(version, portal_rules));
        run.step({ticket(1, {}, 0)});
        std::vector<CommandBody> build;
        for (int z = 3; z < 7; ++z)
            for (int x = 1; x <= 8; ++x) build.push_back(place({x, 3, z}, blocks::hopper()));
        run.step(std::move(build));
        // Replace an empty hopper each time so there are no spilled items to pick up.
        for (auto pos : {hopper, BlockPos{1, 3, 3}}) {
            run.step();
            run.step({place(pos, blocks::air())});
            const auto saved = run.step({place(pos, blocks::hopper()), insert(pos, 0, items::stone, 2)});
            const auto* be = block_entity_at(saved, pos);
            require(be && be->slots.front().count == 2, "the new hopper holds both items");
            run.open(saved);
        }
    }
}

CIRCUIT_TEST("a ready composter can still feed a hopper when its bone meal cannot drop") {
    constexpr auto above = hopper.relative(Direction::up);
    for (auto version : versions) {
        Replay run(**BundleRegistry::select_for_replay(version, portal_rules));
        run.step({ticket(1, {}, 0)});
        auto ready = run.step({place(above, blocks::composter(8))});
        const auto popped = run.step({use_block(above)});
        require(state_at(popped, above) == blocks::composter() && popped.overworld().entities.size() == 1 &&
                popped.overworld().entities.front().item().stack == ItemStack{items::bone_meal, 1}, "one manual drop");
        ready.next_entity_id = UINT64_MAX;
        run.open(ready);
        const auto waiting = run.step({use_block(above)});
        require(state_at(waiting, above) == blocks::composter(8) && waiting.overworld().entities.empty(), "still ready");
        run.open(waiting);
        const auto taken = run.step({place(hopper, blocks::hopper())});
        const auto* be = block_entity_at(taken, hopper);
        require(state_at(taken, above) == blocks::composter() && be && be->slots.front() == ItemStack{items::bone_meal, 1} &&
                taken.overworld().entities.empty(), "one direct transfer after restore");
        timer(taken, hopper, 8, taken.time);
    }
}

CIRCUIT_TEST("a hopper pushes into the front chest before drawing from above on each eighth tick") {
    // hopper_chain on both releases, restored just before the first push.
    const BlockPos top{5, 4, 5}, front{6, 3, 5};
    for (auto version : versions) {
        Replay run(**BundleRegistry::select_for_replay(version, portal_rules));
        run.step({ticket(1, {}, 0)});
        auto state = run.step({place(top, blocks::chest()), insert(top, 0, items::iron_ingot, 3),
                               place(hopper, blocks::hopper(Direction::east)), place(front, blocks::chest())});
        const auto check = [&](int above, int inside, int ahead) {
            const auto count = [&](BlockPos pos) {
                const auto* be = block_entity_at(state, pos);
                require(be, "all three inventories present");
                return be->slots.at(0).count;
            };
            require(count(top) == above && count(hopper) == inside && count(front) == ahead, "ingots in slot zero");
        };
        check(2, 1, 0);
        for (int i = 0; i < 7; ++i) state = run.step();
        check(2, 1, 0);
        run.open(state);
        state = run.step();
        check(1, 1, 1);
        for (int i = 0; i < 8; ++i) state = run.step();
        check(0, 1, 2);
        for (int i = 0; i < 8; ++i) state = run.step();
        check(0, 0, 3);
    }
}

CIRCUIT_TEST("hoppers draw from furnace and brewing stand bottom slots in order across a restore") {
    const BlockPos furnace{5, 4, 5}, bottles{8, 3, 5}, stand{8, 4, 5};
    for (auto version : versions) {
        Replay run(**BundleRegistry::select_for_replay(version, portal_rules));
        run.step({ticket(1, {}, 0)});
        run.step({place(furnace, blocks::furnace(blocks::FurnaceKind::furnace, Direction::north)),
                  place(stand, blocks::brewing_stand()), place(hopper, blocks::hopper()), place(bottles, blocks::hopper())});
        auto state = run.step({insert(furnace, 1, items::bucket, 1), insert(furnace, 2, items::iron_ingot, 1),
                               insert(stand, 3, items::glass_bottle, 1), insert(stand, 1, items::potion, 1)});
        const auto held = [&](BlockPos p, std::size_t slot, std::uint16_t item) {
            const auto* be = block_entity_at(state, p);
            return be && be->slots.at(slot) == ItemStack{item, 1};
        };
        require(held(hopper, 0, items::iron_ingot) && held(furnace, 1, items::bucket), "result before bucket");
        require(held(bottles, 0, items::potion) && held(stand, 3, items::glass_bottle), "potion before ingredient slot");
        run.open(state);
        for (int i = 0; i < 8; ++i) state = run.step();
        require(held(hopper, 1, items::bucket) && held(bottles, 1, items::glass_bottle), "next eligible slots after cooldown");
    }
}

CIRCUIT_TEST("replacing a hopper in a still ticking column reverses competition for the last slot") {
    const BlockPos west{15, 0, 0}, chest{16, 0, 0}, east{17, 0, 0};
    for (auto version : versions) {
        Replay run(**BundleRegistry::select_for_replay(version, portal_rules));
        run.step({ticket(1, {}, 1)});
        std::vector<CommandBody> build{place(chest, blocks::chest()), place(east, blocks::hopper(Direction::west)),
                                       place(west, blocks::hopper(Direction::east))};
        for (std::uint8_t i = 0; i < 27; ++i) build.push_back(insert(chest, i, items::stone, i == 26 ? 63 : 64));
        run.step(std::move(build));
        auto state = run.step({insert(west, 0, items::stone, 1), insert(east, 0, items::stone, 1)});
        const auto count = [&](BlockPos pos, std::size_t slot = 0) {
            const auto* be = block_entity_at(state, pos);
            require(be, "competition inventory present");
            return be->slots.at(slot).count;
        };
        require(!count(east) && count(west) == 1 && count(chest, 26) == 64, "creation order beats column order");
        run.step();
        state = run.step({place(east, blocks::air()), place(east, blocks::hopper(Direction::west)),
                          insert(east, 0, items::stone, 1), InsertItem{chest, 26, {items::stone, 63}, true}});
        require(!count(west) && count(east) == 1 && count(chest, 26) == 64, "the replacement now goes last");
    }
}

CIRCUIT_TEST("a comparator subtracts side dust from a full hopper through stone") {
    // comparator_signal, including the change to compare mode.
    const BlockPos source{0, 0, 7}, reader{2, 0, 7}, lever{2, 0, 3};
    for (auto version : versions) {
        Replay run(**BundleRegistry::select_for_replay(version, portal_rules));
        run.step({ticket(1, {}, 0), SetGameRule{"randomTickSpeed", 0}});
        std::vector<CommandBody> build;
        for (int z = 3; z <= 7; ++z) build.push_back(place({2, -1, z}, blocks::stone()));
        for (int x = 0; x <= 4; ++x)
            if (x != 2) build.push_back(place({x, -1, 7}, blocks::stone()));
        build.push_back(place(source, blocks::hopper()));
        build.push_back(place({1, 0, 7}, blocks::stone()));
        build.push_back(place(reader, blocks::comparator(Direction::east, true)));
        for (int x : {3, 4}) build.push_back(place({x, 0, 7}, blocks::wire()));
        for (int z : {6, 5, 4}) build.push_back(place({2, 0, z}, blocks::wire()));
        build.push_back(place(lever, blocks::lever()));
        run.step(std::move(build));
        std::vector<CommandBody> fill;
        for (std::uint8_t i = 0; i < 5; ++i) fill.push_back(insert(source, i, items::stone, 64));
        run.step(std::move(fill));
        const auto output = [](const WorldDump& state, int level) {
            require(state_at(state, {3, 0, 7}).level() == level && state_at(state, {4, 0, 7}).level() == level - 1,
                    "power at both output wires");
        };
        output(run.step(), 15);
        run.step();
        run.step({use_lever(lever)});
        output(run.step(), 2);
        output(run.step({use_block(reader)}), 15);
    }
}

CIRCUIT_TEST("pending hopper waits for its first eligible tick on player worlds only") {
    for (auto version : versions) {
        for (const auto* bundle : {*BundleRegistry::select_for_simulation(version),
                                  *BundleRegistry::select_for_replay(version, identity_rules),
                                  *BundleRegistry::select_for_replay(version, player_rules)}) {
            const auto initial = bundle->rules->id == player_rules ? -1 : 0;
            Replay run(*bundle);
            run.step({loading});
            timer(run.step({place(hopper, blocks::hopper())}), hopper, initial, 0);
            timer(run.step({place(hopper, blocks::hopper(Direction::east))}), hopper, initial, 0);
            const auto saved = run.step({RemoveTicket{1}});
            timer(saved, hopper, initial, 0);
            run.open(saved);
            timer(run.step(), hopper, initial, 0);
            timer(run.step({ticket(2, {}, 0)}), hopper, initial, 0);
            for (Tick t = 1; t < reload_resume; ++t) timer(run.step(), hopper, initial, 0);
            const auto resumed = run.step();
            timer(resumed, hopper, 0, resumed.time);
        }
    }
}

CIRCUIT_TEST("pending hopper takes no extra tick when powered, transferring or receiving") {
    for (auto version : versions) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, player_rules);
        const BlockPos bottom{5, 2, 5}, source{10, 3, 5}, target{11, 3, 5}, disabled{5, 3, 10};
        for (bool receiver_first : {false, true}) {
            Replay run(bundle);
            run.step({loading});
            const auto from = place(source, blocks::hopper(Direction::east));
            const auto to = place(target, blocks::hopper());
            const auto waiting = run.step({place(hopper, blocks::hopper()), place(bottom, blocks::chest()),
                                           insert(hopper, 0, items::stone, 2), receiver_first ? to : from,
                                           receiver_first ? from : to, insert(source, 0, items::stone, 2),
                                           place(disabled, blocks::hopper()), place({4, 3, 10}, blocks::redstone_block())});
            for (auto pos : {hopper, disabled, source, target}) timer(waiting, pos, -1, 0);
            require(!state_at(waiting, disabled).flag(), "hopper is disabled");
            run.open(waiting);
            const auto first = run.step({ticket(2, {}, 0)});
            timer(first, disabled, 0, first.time);
            timer(first, hopper, 8, first.time);
            timer(first, source, 8, first.time);
            timer(first, target, 7, first.time);
            for (auto pos : {hopper, bottom, source, target})
                require(block_entity_at(first, pos) && block_entity_at(first, pos)->slots.front().count == 1,
                        "one item transferred immediately");
            require(std::ranges::find(run.strict->persistence().columns, ChunkKey{ow, {}}) != run.strict->persistence().columns.end(),
                    "first tick dirties the hopper column");
            const auto next = run.step();
            timer(next, hopper, 7, next.time);
            timer(next, target, 6, next.time);
            timer(next, disabled, 0, next.time);
        }
    }
}

CIRCUIT_TEST("pending hopper requires a valid block, timer and rule set at restore") {
    for (auto version : versions) {
        for (const auto* bundle : {*BundleRegistry::select_for_simulation(version),
                                  *BundleRegistry::select_for_replay(version, identity_rules),
                                  *BundleRegistry::select_for_replay(version, player_rules)}) {
            Replay run(*bundle);
            run.step({loading});
            const auto valid = run.step({place(hopper, blocks::hopper())});
            for (int timer : {0, 255}) {
                auto state = valid;
                state.level(ow).block_entities.front().second.cooldown = static_cast<std::int16_t>(timer);
                run.open(state);
                const auto active = run.step({ticket(2, {}, 0)});
                const auto* be = block_entity_at(active, hopper);
                require(be && be->cooldown == (timer ? timer - 1 : 0), "historical timers count down without reinterpretation");
                if (bundle->rules->id == player_rules)
                    require(digest(state) != digest(valid) &&
                            runtime::persistence_between(valid, state) == runtime::PersistenceChanges{false, {}, {{ow, {}}}},
                            "pending differs from every historical sentinel candidate");
            }
            for (const auto& factory : {runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
                const auto invalid = [&](auto modify) {
                    auto state = valid;
                    auto& l = state.level(ow);
                    modify(l, l.block_entities.front().second);
                    bool refused = false;
                    try { (void)factory(*bundle, 7, {}, &state); } catch (const std::invalid_argument&) { refused = true; }
                    require(refused, "invalid cooldown rejected before execution");
                };
                invalid([](auto&, auto& be) { be.cooldown = -2; });
                invalid([](auto&, auto& be) { be.cooldown = 256; });
                if (bundle->rules->id != player_rules) {
                    invalid([](auto&, auto& be) { be.cooldown = -1; });
                    continue;
                }
                invalid([](auto&, auto& be) { be.ticked = 1; });
                invalid([](auto&, auto& be) { be.kind = BlockType::chest; });
                invalid([](auto&, auto& be) { be.slots.pop_back(); });
                invalid([](auto& level, auto&) { level.blocks.clear(); });
                invalid([](auto& level, auto&) { level.blocks.front().second = blocks::chest().raw(); });
            }
        }
    }
}
} // namespace
