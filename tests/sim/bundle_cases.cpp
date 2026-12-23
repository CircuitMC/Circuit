// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/bundle_fixture.hpp"
#include <circuit/contracts/bundle_use.hpp>
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
using namespace circuit::test::bundle_fixture;
namespace rt = circuit::runtime;

struct Menu : Bags {
    DimensionId dimension;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;

    Menu(const char* id, DimensionId level = DimensionId::overworld, std::string_view rules = portal_rules)
        : Bags(id, rules), dimension(level) {
        WorldDump initial;
        initial.next_entity_id = 1;
        initial.entity_namespace = ns;
        open(initial);
        step({ticket(1, {}, 0)});
        step({place({2, 63, 2}, blocks::stone()), PlayerPresence{owner_key, feet}, PlayerMode{owner_key, 0}});
    }
    void open(const WorldDump& state) {
        rt::EngineOptions options;
        options.data = data;
        strict = rt::strict_engine_factory()(bundle, 41, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, options, &state);
    }
    PlayerInventory step(std::vector<CommandBody> commands) {
        const auto actions = admit(std::move(commands), [&](std::size_t) { return dimension; });
        strict->advance(actions);
        oracle->advance(actions);
        require(strict->dump() == oracle->dump() && strict->trace() == oracle->trace() &&
                strict->events() == oracle->events() && strict->changes() == oracle->changes() &&
                strict->persistence() == oracle->persistence(), "matching menu mutations and ordered feedback");
        return strict->player(owner_key).value_or(PlayerInventory{});
    }
    PlayerInventory put(ItemStack a, ItemStack b, bool carried = false) {
        return step({SetPlayerSlot{owner_key, 36, a}, SetPlayerSlot{owner_key, 37, b},
                     click(carried ? 36 : 37), click(carried ? 37 : 36)});
    }
    void heard(BundleUse op) const {
        const auto events = of_kind(strict->events(), TraceKind::bundle_use);
        require(events.size() == 1 && bundle_use_data(events.front()) == op && events.front().dimension == dimension &&
                events.front().a == owner_key.hi && events.front().b == owner_key.lo && events.front().pos == block_of(feet),
                "single bundle action for the correct player and level");
    }
};

CIRCUIT_TEST("bundle menu inserts from either side and a secondary click extracts the selected stack") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (bool carried : {false, true}) {
            Menu h(version);
            const auto start = h.bag({{items::stone, 3}, {items::dirt, 1}, {items::egg, 2}});
            const auto merged = h.bag({{items::dirt, 10}, {items::stone, 3}, {items::egg, 2}});
            const auto rest = h.bag({{items::dirt, 10}, {items::egg, 2}});
            const auto next = h.bag({{items::stone, 3}, {items::egg, 2}});
            auto inv = h.put(start, {items::dirt, 9}, carried);
            require(inv.slots[37].empty() && (carried ? inv.cursor : inv.slots[36]) == merged &&
                    (carried ? inv.slots[36] : inv.cursor).empty(), "matching stack moves to the front");
            h.heard(BundleUse::insert);
            inv = h.step({carried ? click(37, true) : click(36, true, 1)});
            require(carried ? inv.cursor == next && inv.slots[37] == ItemStack{items::dirt, 10} :
                              inv.slots[36] == rest && inv.cursor == ItemStack{items::stone, 3},
                    "default cursor entry or chosen menu index");
            h.heard(BundleUse::extract);
        }
        Menu swap(version);
        const auto bag = swap.bag({{items::stone, 3}});
        const auto inv = swap.step({SetPlayerSlot{owner_key, 36, bag}, SetPlayerSlot{owner_key, 37, {items::egg, 2}},
                                    click(37), click(36, true)});
        require(inv.slots[36] == ItemStack{items::egg, 2} && inv.cursor == bag &&
                of_kind(swap.strict->events(), TraceKind::bundle_use).empty(), "occupied secondary click swaps");
    }
}

CIRCUIT_TEST("bundle menu respects ordinary, custom and nested stack capacities without rounding") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (const auto limit : {16, 17, 37, 64, 99}) {
            Menu h(version);
            const auto start = h.bag({{items::stone, 47}}, items::blue_bundle);
            ItemStack offered{items::dirt, static_cast<std::uint8_t>(limit)};
            if (limit == 16) offered.item = items::egg;
            else if (limit != 64)
                offered.components = ComponentPatch::make(h.bundle.protocol, {{1, {static_cast<std::byte>(limit)}}}, {},
                                                         {.max_stack_size = static_cast<std::uint8_t>(limit), .max_damage = {}});
            auto taken = offered;
            taken.count = static_cast<std::uint8_t>(17 * limit / 64);
            const auto partial = h.bag({taken, {items::stone, 47}}, items::blue_bundle);
            auto inv = h.put(start, offered);
            offered.count -= taken.count;
            require(inv.slots[36] == partial && inv.cursor == offered, "take exactly what fits in 17/64");
            h.heard(BundleUse::insert);
        }
        for (const int count : {57, 58}) {
            Menu h(version);
            const ItemStack stack{items::stone, static_cast<std::uint8_t>(count)};
            const auto inner = h.bag({{items::dirt, 3}});
            const auto base = h.bag({stack});
            const auto filled = h.bag({inner, stack});
            const auto inv = h.put(base, inner, true);
            require(count == 57 ? inv.cursor == filled && inv.slots[37].empty() :
                                  inv.cursor == base && inv.slots[37] == inner, "nesting costs another four units");
            h.heard(count == 57 ? BundleUse::insert : BundleUse::failed);
        }
    }
}

CIRCUIT_TEST("bundle menu failures keep protected, disabled and unreadable contents intact") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Menu h(version);
        const auto bag = h.bag({});
        const ItemStack box{items::blue_shulker_box, 1};
        auto inv = h.put(bag, box);
        require(inv.slots[36] == bag && inv.cursor == box, "shulker box refused with room left");
        h.heard(BundleUse::failed);
        Menu missing(version);
        const auto opaque = missing.bag({{items::dirt, 7}});
        missing.data->with_bundle = {};
        inv = missing.put(opaque, {items::stone, 3});
        require(inv.slots[36] == opaque && inv.cursor == ItemStack{items::stone, 3}, "no write callback cannot lose contents");
        Menu disabled(version);
        const std::uint16_t type = h.bundle.protocol == 769 ? 40 : 41;
        const ItemStack plain{items::bundle, 1, 0, ComponentPatch::make(h.bundle.protocol, {}, {type}, {})};
        inv = disabled.put(plain, {items::dirt, 1});
        require(inv.cursor == plain && inv.slots[36] == ItemStack{items::dirt, 1}, "explicit removal disables packing");
        Menu old(version, DimensionId::overworld, player_rules);
        inv = old.put(bag, {items::dirt, 1});
        require(inv.cursor == bag && inv.slots[36] == ItemStack{items::dirt, 1}, "earlier rules continue to swap");
    }
}

CIRCUIT_TEST("direct throws from the hand and both menu paths attach only the player's source UUID in v15") {
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) for (const auto rules : {player_rules, portal_rules})
        for (int mode : {0, 1, 2}) for (bool one : {false, true}) {
            Menu h(id, DimensionId::overworld, rules);
            h.step({SetPlayerSlot{owner_key, 36, {items::stone, 3}}});
            if (!mode) h.step({DropItem{owner_key, 36, !one, hand, velocity}});
            else if (mode == 1) {
                auto action = click(36);
                action.mode = 4;
                action.button = one ? 0 : 1;
                h.step({action});
            } else {
                h.step({click(36), click(-999, one)});
            }
            const auto state = h.strict->dump();
            require(state.overworld().entities.size() == 1, "one manual throw");
            const auto& e = state.overworld().entities.front();
            require(e.item().stack.count == (one ? 1 : 3) && !e.item_owner(), "quantity and public pickup");
            if (rules == portal_rules)
                require(e.item_thrower() == circuit::entity::Uuid{owner_key.hi, owner_key.lo}, "player origin");
            else require(!e.item_thrower(), "unchanged legacy state");
        }
}

CIRCUIT_TEST("bundle hand drop validates the active hand and allocates the entity before changing storage") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (const auto level : {DimensionId::overworld, DimensionId::the_nether, DimensionId::the_end}) {
            Menu h(version, level);
            const auto bag = h.bag({{items::dirt, 2}, {items::stone, 3}});
            const auto rest = h.bag({{items::dirt, 2}});
            auto inv = h.step({SetPlayerSlot{owner_key, 36, bag}, SetPlayerSlot{owner_key, 37, bag}, drop(1, 37), drop(2)});
            require(inv.slots[36] == bag && inv.slots[37] == bag && h.strict->dump().level(level).entities.empty(),
                    "an inactive hand or stale index never falls back to dropping the whole bag");
            const auto before = h.strict->dump();
            inv = h.step({drop(1)});
            const auto saved = h.strict->dump();
            const auto& entities = saved.level(level).entities;
            require(inv.slots[36] == rest && entities.size() == 1 && entities.front().item().stack == ItemStack{items::stone, 3} &&
                    !entities.front().item_owner() &&
                    entities.front().item_thrower() == circuit::entity::Uuid{owner_key.hi, owner_key.lo} &&
                    entities.front().item().pickup_delay + entities.front().item().age == 40,
                    "one whole selected stack with player pickup delay");
            h.heard(BundleUse::drop);
            auto exhausted = before;
            exhausted.next_entity_id = UINT64_MAX;
            h.open(exhausted);
            inv = h.step({PlayerPresence{owner_key, feet}, drop(0)});
            require(inv.slots[36] == bag && h.strict->dump().level(level).entities.empty() &&
                    of_kind(h.strict->events(), TraceKind::bundle_use).empty(), "exhausted identity leaves the bag alone");
        }
    }
}
} // namespace
