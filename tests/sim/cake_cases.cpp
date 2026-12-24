// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/cake_use.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <cmath>

namespace {
using namespace circuit::test;
constexpr PlayerKey player{17, 31};
constexpr BlockPos table{8, 64, 8};
constexpr auto floor_block = table.relative(Direction::down);
constexpr Vec3 feet{6.5, 64, 8.5};
constexpr auto surface = DimensionId::overworld;

struct Table {
    const VersionBundle& bundle;
    const DimensionId level;
    Admissions admit;
    std::unique_ptr<circuit::runtime::Engine> strict, oracle;

    explicit Table(std::string_view release, DimensionId dim = surface, std::string_view rules = portal_rules)
        : bundle(**BundleRegistry::select_for_replay(release, rules)), level(dim) {
        WorldDump initial;
        initial.next_entity_id = 1;
        initial.entity_namespace = circuit::entity::Uuid{23, 9};
        initial.difficulty = 2;
        open(initial);
        step({ticket(7, {}, 0)});
        step({place({6, 63, 8}, blocks::stone()), place(floor_block, blocks::stone()), PlayerPresence{player, feet},
              PlayerMode{player, 0}});
    }
    void open(const WorldDump& state) {
        strict = circuit::runtime::strict_engine_factory()(bundle, 41, {}, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, {}, &state);
        require(strict->dump() == oracle->dump(), "both engines open the table");
    }
    void hungry() {
        auto state = strict->dump();
        auto& diner = *state.players.at(0).avatar;
        diner.food = 0;
        diner.saturation = 0;
        open(state);
        step({PlayerPresence{player, feet}});
    }
    WorldDump step(std::vector<CommandBody> actions = {}) {
        const auto commands = admit(std::move(actions), [&](std::size_t) { return level; });
        strict->advance(commands);
        oracle->advance(commands);
        const auto result = strict->dump();
        require(result == oracle->dump() && strict->trace() == oracle->trace() && strict->events() == oracle->events() &&
                strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                "matching food, cake block, drops, receipts and dirty levels");
        return result;
    }
    BlockState block(std::string_view name, std::initializer_list<registry::Property> fields = {}) const {
        const auto id = registry::find_block(bundle.schema.content_release, name).value();
        auto properties = registry::properties(registry::block(id).default_state);
        for (const auto& [k, v] : fields)
            for (auto& [key, value] : properties)
                if (key == k) value = v;
        return BlockState::registered(registry::state_of(id, properties).value());
    }
    PlayerUse click(float height = .5f, std::uint8_t slot = 36) const {
        PlayerUse use{player, slot, table, Direction::north, Direction::east, Direction::east, false, true, 3, 3};
        use.cursor_y = height;
        return use;
    }
    PlayerUse place_on_table() const {
        auto use = click(1);
        use.pos = floor_block;
        use.face = Direction::up;
        return use;
    }
    void receipt(CakeUse action, std::uint8_t slot = 36) const {
        const auto events = of_kind(strict->events(), TraceKind::cake_use);
        require(events.size() == 1 && events.front().pos == table && events.front().dimension == level &&
                events.front().a == player.hi && events.front().b == player.lo &&
                cake_use_data(events.front()) == CakeUseEvent{action, slot}, "one receipt in the right hand and level");
    }
    void quiet() const { require(of_kind(strict->events(), TraceKind::cake_use).empty(), "no cake receipt"); }
};

CIRCUIT_TEST("cake servings advance to air and feed a comparator directly or through a solid block") {
    using enum Direction;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (int gap : {0, 1}) {
        Table t(version);
        t.hungry();
        const auto sensor = table.relative(north, gap + 1);
        const auto dust = sensor.relative(north);
        std::vector<CommandBody> setup{place(sensor.relative(down), blocks::stone()), place(dust.relative(down), blocks::stone()),
            place(sensor, blocks::comparator(north)), place(dust, blocks::wire()), SetPlayerSlot{player, 36, {items::cake, 1}}};
        if (gap) setup.emplace_back(place(table.relative(north), blocks::stone()));
        setup.emplace_back(t.place_on_table());
        auto state = t.step(std::move(setup));
        t.receipt(CakeUse::place_cake);
        require(state_at(state, table) == t.block("cake") && state.players[0].slots[36].empty(), "one cake on the table");
        for (int i = 0; i <= 7; ++i) {
            if (i) {
                state = t.step({t.click()});
                t.receipt(CakeUse::bite);
                const auto expected = i == 7 ? blocks::air() : t.block("cake", {{"bites", std::to_string(i)}});
                const auto& a = *state.players[0].avatar;
                require(state_at(state, table) == expected && a.food == 2 * i &&
                        std::abs(a.saturation - .4f * i) < .00001f, "two hunger points and four tenths saturation per slice");
            }
            t.step();
            // A comparator that reads through a block does not hear that the
            // block it reads is gone (comparator_blocks, by command).
            require(state_at(t.step(), dust).level() == (gap && i == 7 ? 2 : 14 - 2 * i),
                    "comparator loses two points on each bite");
        }
    }
}

CIRCUIT_TEST("cake candle insertion, extinguishing and the first slice honor both hands in all levels") {
    for (auto version : {"java-1.21.4", "java-1.21.8"})
        for (auto dim : {surface, DimensionId::the_nether, DimensionId::the_end}) {
            Table t(version, dim);
            const auto full = t.block("cake");
            const auto plain = t.block("red_candle_cake");
            const auto lit = t.block("red_candle_cake", {{"lit", "true"}});
            t.step({place(table, full), t.click()});
            t.quiet();
            auto add = t.click(.75f, 45);
            add.cooling = true;
            auto state = t.step({SetPlayerSlot{player, 45, {items::red_candle, 2}}, add});
            t.receipt(CakeUse::add_candle, 45);
            require(state_at(state, table, dim) == plain && state.players.at(0).slots[45].count == 1, "a cooling item decorates the cake");
            t.step({SetPlayerSlot{player, 45, {}}, place(table, lit), t.click()});
            t.quiet();
            state = t.step({t.click(std::nextafter(.5f, 1.f), 45)});
            t.receipt(CakeUse::extinguish, 45);
            require(state_at(state, table, dim) == plain, "the first representable height above a half extinguishes");
            t.hungry();
            t.step({place(table, lit), t.click(.5f, 45)});
            t.quiet();
            state = t.step({t.click()});
            t.receipt(CakeUse::bite);
            require(state_at(state, table, dim) == t.block("cake", {{"bites", "1"}}) &&
                    state.level(dim).entities.size() == 1, "the main hand gets the first slice and releases a candle");
            const auto birth = t.strict->appearance(dim, {1}).value();
            require(birth.item().stack == ItemStack{items::red_candle, 1} && birth.item().pickup_delay == 10 &&
                    birth.velocity.y == .2, "one matching candle with a block drop delay");
            state = t.step({SetGameRule{"doTileDrops", 0}, place(table, plain), t.click()});
            require(state.level(dim).entities.size() == 1 && state.players.at(0).avatar->food == 4,
                    "the drop rule does not remove the food");
        }
}

CIRCUIT_TEST("cake interaction checks hand, mode, reach and available drop identities before making changes") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Table t(version);
        const auto lit = t.block("candle_cake", {{"lit", "true"}});
        const auto bare = t.block("candle", {{"lit", "true"}});
        const auto entry = t.step({PlayerMode{player, 2, true}, place(table, bare), t.click(.7f)});
        require(entry.players.at(0).avatar->game_mode == 2 && state_at(entry, table) == bare,
                "adventure leaves the lit candle intact");
        t.quiet();
        auto state = t.step({place(table, lit), t.click(.7f)});
        t.receipt(CakeUse::extinguish);
        require(state_at(state, table) == t.block("candle_cake"), "adventure distinguishes a cake from a bare candle");
        state = t.step({PlayerMode{player, 1}, t.click()});
        t.quiet();
        require(state_at(state, table) == t.block("candle_cake"), "a stale survival flag cannot spend the hand");
        auto creative = t.click();
        creative.survival = false;
        state = t.step({creative});
        t.receipt(CakeUse::bite);
        require(state.players.at(0).avatar->food == 20 && state.level(surface).entities.size() == 1,
                "creative can take a slice at full hunger and release a candle");
        t.step({PlayerMode{player, 0}, place(table, t.block("cake")), SetPlayerSlot{player, 36, {items::candle, 3}}});
        auto far = t.click();
        far.reach = 2;
        auto sneaking = t.click();
        sneaking.sneaking = true;
        sneaking.free = 0;
        state = t.step({far, t.click(.6f, 37), sneaking});
        t.quiet();
        require(state.players.at(0).slots[36].count == 3 && state_at(state, table) == t.block("cake"),
                "reach, hand changes and sneaking do not install a candle");
        Table full(version);
        full.hungry();
        auto exhausted = full.step({place(table, lit)});
        exhausted.next_entity_id = UINT64_MAX;
        full.open(exhausted);
        state = full.step({PlayerPresence{player, feet}, full.click()});
        full.quiet();
        require(state_at(state, table) == lit && state.players.at(0).avatar->food == 0,
                "no partial bite when the candle has no available identity");
        Table old(version, surface, player_rules);
        old.step({place(table, lit), old.click(.7f)});
        old.quiet();
    }
}

CIRCUIT_TEST("cake support and lit candle stacks distinguish a solid base from its center face") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Table t(version);
        const auto slab = t.block("oak_slab");
        auto state = t.step({place(floor_block, slab), SetPlayerSlot{player, 36, {items::cake, 1}}, t.place_on_table()});
        require(state_at(state, table) == t.block("cake"), "a cake stands on a bottom slab");
        state = t.step({place(floor_block, blocks::air())});
        require(state_at(state, table).is_air() && state.level(surface).entities.empty(), "unsupported cake goes without an item");
        state = t.step({place(floor_block, slab), SetPlayerSlot{player, 36, {items::candle, 5}}, t.place_on_table()});
        t.quiet();
        require(state_at(state, table).is_air(), "a candle needs a raised central support");
        state = t.step({place(floor_block, blocks::stone()), place(table, blocks::water_source()), t.place_on_table()});
        t.receipt(CakeUse::place_candle);
        require(state_at(state, table) == t.block("candle", {{"waterlogged", "true"}}), "a water source stays in the candle");
        const auto lit = t.block("candle", {{"lit", "true"}});
        state = t.step({place(table, lit), t.click(), t.click(), t.click()});
        const auto group = t.block("candle", {{"lit", "true"}, {"candles", "4"}});
        require(state_at(state, table) == group && state.players.at(0).slots[36].count == 1,
                "stacking to four preserves the lit state");
        state = t.step({place(floor_block, blocks::air())});
        require(state_at(state, table) == group, "removing the base leaves existing candles in place");
        state = t.step({place(floor_block, blocks::stone()), place(table, t.block("blue_candle_cake")),
                        place(floor_block, blocks::air())});
        require(state_at(state, table).is_air() && state.level(surface).entities.size() == 1 &&
                t.strict->appearance(surface, {1})->item().stack == ItemStack{items::blue_candle, 1},
                "removing the base of a decorated cake releases only its candle");
    }
}
} // namespace
