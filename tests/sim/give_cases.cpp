// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <algorithm>
#include <bit>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
constexpr PlayerKey owner{661, 12}, stranger{661, 13};
constexpr auto level = DimensionId::overworld;

struct Grant {
    const VersionBundle& bundle;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;
    explicit Grant(std::string_view id) : bundle(**BundleRegistry::select_for_replay(id, portal_rules)) {
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{90, 4};
        initial.next_entity_id = 1;
        open(initial);
        step({ticket(9, {}, 1)});
        step({PlayerPresence{owner, {9.5, 64, 6.5}}, PlayerPresence{stranger, {9.5, 64, 6.5}}, PlayerMode{owner, 0}});
    }
    void open(const WorldDump& world) {
        strict = rt::strict_engine_factory()(bundle, 802, {}, &world);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 802, {}, &world);
        require(strict->dump() == oracle->dump(), "restore grant history");
    }
    WorldDump step(std::vector<CommandBody> body = {}) {
        const auto list = admit(std::move(body));
        strict->advance(list);
        oracle->advance(list);
        auto now = strict->dump();
        require(now == oracle->dump() && strict->trace() == oracle->trace() && strict->events() == oracle->events() &&
                strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                "identical grant state, trace and dirty columns");
        return now;
    }
    std::vector<CommandBody> full() {
        std::vector<CommandBody> slots;
        for (std::uint8_t slot = 9; slot <= 44; ++slot) slots.emplace_back(SetPlayerSlot{owner, slot, {items::stone, 64}});
        return slots;
    }
};

CIRCUIT_TEST("give splits insertions into one-tick appearances and independent pickup sounds") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Grant g(id);
        const auto inputs = g.admit({PlayerGive{owner, {items::arrow, 1}, 65, 12983}});
        const auto prefix = g.strict->apply_command_prefix(inputs);
        require(prefix == g.oracle->apply_command_prefix(inputs), "frozen slot and event order");
        const auto grants = of_kind(prefix.events, TraceKind::player_give);
        require(grants.size() == 2, "one appearance per portion");
        const auto now = g.step({PickUp{stranger, {grants.front().a}, 36, true}});
        const auto& slots = now.players.at(0).slots;
        require(slots[36] == ItemStack{items::arrow, 64} && slots[37] == ItemStack{items::arrow, 1}, "merge order");
        circuit::entity::Uuid prior;
        for (const auto& grant : grants) {
            const auto appearance = g.strict->appearance(level, {grant.a});
            require(appearance && appearance == g.oracle->appearance(level, {grant.a}) && appearance->uuid != prior,
                    "matching transient identities");
            const auto& e = *appearance;
            prior = e.uuid;
            require(e.position == Vec3{9.5, 65.31999999284744, 6.5} && e.item().stack == ItemStack{items::arrow, 1} &&
                    !e.item_owner() && e.item().age == 5999 && e.item().pickup_delay == 32767 &&
                    e.item().fire == (g.bundle.protocol == 769 ? -1 : 0) && e.item().health == 5, "frozen grant image");
        }
        require(of_kind(g.strict->events(), TraceKind::player_give).size() == 2, "birth links are visible");
        const auto sounds = of_kind(g.strict->events(), TraceKind::give_feedback);
        require(sounds.size() == 2 && sounds[0].b != sounds[1].b && sounds[0].c == 64 && sounds[1].c == 1,
                "two pickup sounds");
        for (const auto& s : sounds) {
            const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(s.a));
            require(pitch >= 0.6f && pitch <= 3.4f, "sound pitch");
        }
        require(now.level(level).entities.empty() && now.players.at(1).slots[36].empty() &&
                of_kind(g.strict->trace(), TraceKind::command_rejected).size() == 1, "expire without collection");
    }
}

CIRCUIT_TEST("give stores a partial remainder for just the intended recipient even after a restart") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Grant g(id);
        auto commands = g.full();
        commands.emplace_back(SetPlayerSlot{owner, 36, {items::arrow, 39}});
        commands.emplace_back(PlayerGive{owner, {items::arrow, 1}, 50, 331, true});
        const auto now = g.step(std::move(commands));
        require(now.players.at(0).slots[36] == ItemStack{items::arrow, 64}, "fill the available room");
        const auto& e = now.level(level).entities.at(0);
        const auto born = g.strict->appearance(level, e.id);
        require(born && born == g.oracle->appearance(level, e.id) && born->item_owner() == owner &&
                born->item().stack == ItemStack{items::arrow, 25} && !born->item().age && !born->item().pickup_delay &&
                born->position == Vec3{9.5, 64.96999996900558, 6.5} && e.item().age == 1 && e.item_owner() == owner,
                "remainder and crouched origin");
        const auto feedback = of_kind(g.strict->events(), TraceKind::give_feedback);
        require(feedback.size() == 1 && !feedback.front().a && !feedback.front().b && feedback.front().c == 25,
                "no sound on overflow");
        g.open(now);
        const auto kept = g.step({PickUp{stranger, e.id, 36, true}});
        require(kept.level(level).entities.at(0).item_owner() == owner && kept.players.at(1).slots[36].empty() &&
                of_kind(g.strict->trace(), TraceKind::command_rejected).size() == 1, "no creative bypass");
        const auto taken = g.step({SetPlayerSlot{owner, 36, {}}, PickUp{owner, e.id, 36}});
        require(taken.level(level).entities.empty() && taken.players.at(0).slots[36] == ItemStack{items::arrow, 25},
                "intended player can collect");
    }
}

CIRCUIT_TEST("give preflights every birth and refuses an item-specific overflow before any write") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Grant g(id);
        const auto now = g.step({PlayerGive{owner, {items::bow, 1}, 101, 1}});
        require(now.players.at(0).slots[36].empty() && now.level(level).entities.empty() &&
                of_kind(g.strict->trace(), TraceKind::command_rejected).size() == 1, "too many unstackable items");
        auto scarce = now;
        scarce.next_entity_id = UINT64_MAX - 1;
        g.open(scarce);
        const auto refused = g.step({PlayerGive{owner, {items::arrow, 1}, 65, 40}});
        require(refused.next_entity_id == scarce.next_entity_id && refused.players.at(0).slots[36].empty() &&
                refused.level(level).entities.empty(), "second identity unavailable");
        g.open(now);
        auto commands = g.full();
        commands.emplace_back(PlayerGive{owner, {items::arrow, 1}, 6400, 807});
        const auto full = g.step(std::move(commands));
        const auto& drops = full.level(level).entities;
        require(drops.size() == 100 && std::ranges::all_of(drops, [](const Entity& e) {
            return e.item_owner() == owner && e.item().stack == ItemStack{items::arrow, 64};
        }), "all 100 stacks remain available");
    }
}

CIRCUIT_TEST("component limits cap direct slot replacement and live give portions before publication") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Grant g(id);
        const auto protocol = g.bundle.protocol;
        const auto patch = ComponentPatch::make(protocol, {{1, {std::byte{8}}}}, {2},
                                                 {.max_stack_size = 8, .max_damage = {}});
        const ItemStack unit{items::diamond_pickaxe, 1, 0, patch};
        ItemStack full{items::diamond_pickaxe, 8, 0, patch};
        auto initial = g.step({SetPlayerSlot{owner, 36, full}, PlayerGive{owner, unit, 9, 6024}});
        const auto& slots = initial.players.at(0).slots;
        require(slots[36] == full && slots[37] == full && slots[38] == unit, "split by the effective stack size");
        g.open(initial);
        auto wrong = full;
        ++wrong.count;
        const auto removed = ComponentPatch::make(protocol, {}, {1}, {});
        const auto other = ComponentPatch::make(protocol == 769 ? 772 : 769, {}, {1}, {});
        const auto impossible = ComponentPatch::make(protocol, {{2, {std::byte{3}}}}, {},
                                                      {.max_stack_size = {}, .max_damage = 3});
        auto after = g.step({SetPlayerSlot{owner, 36, wrong}, SetPlayerSlot{owner, 36, {items::stone, 2, 0, removed}},
                             SetPlayerSlot{owner, 36, {items::stone, 1, 0, other}},
                             SetPlayerSlot{owner, 36, {items::stone, 1, 0, impossible}},
                             SetPlayerSlot{owner, 36, {items::diamond_pickaxe, 1, 1, patch}}});
        require(after.players.at(0).slots == slots &&
                of_kind(g.strict->trace(), TraceKind::command_rejected).size() == 5,
                "do not write a conflicting, oversized, foreign or already damaged stack");
    }
}

CIRCUIT_TEST("component limits cover mining after reload, exhausted tools and suppressed wear") {
    constexpr BlockPos pos{8, 64, 4};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Grant g(id);
        const auto protocol = g.bundle.protocol;
        const auto short_lived = ComponentPatch::make(protocol, {{2, {std::byte{2}}}}, {},
                                                      {.max_stack_size = {}, .max_damage = 2});
        const PlayerBreak mine{owner, pos, true, 36};
        ItemStack tool{items::diamond_pickaxe, 1, 0, short_lived};
        auto first = g.step({SetPlayerSlot{owner, 36, tool}, place(pos, blocks::stone()), mine});
        ++tool.damage;
        require(first.players.at(0).slots[36] == tool, "spent one use");
        g.open(first);
        const auto second = g.step({place(pos, blocks::stone()), mine});
        require(second.players.at(0).slots[36].empty(), "the override survives recovery and breaks at two");
        for (const auto& patch : {ComponentPatch::make(protocol, {}, {2}, {}),
                                  ComponentPatch::make(protocol, {{4, protocol == 769 ? std::vector{std::byte{1}} :
                                                                                       std::vector<std::byte>{}}}, {}, {})}) {
            const ItemStack preserved{items::diamond_pickaxe, 1, 0, patch};
            const auto state = g.step({SetPlayerSlot{owner, 36, preserved}, place(pos, blocks::stone()), mine,
                                       WearHeld{owner, 36, items::diamond_pickaxe, 2}});
            require(state.players.at(0).slots[36] == preserved &&
                    of_kind(g.strict->trace(), TraceKind::command_rejected).empty(), "wear without durability is inert");
            g.open(state);
        }
    }
}

CIRCUIT_TEST("component limits apply to flint and steel without consuming a removed durability component") {
    constexpr BlockPos pos{6, 64, 6};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Grant g(id);
        const PlayerUse ignite{owner, 36, pos, Direction::up, Direction::south, Direction::south,
                               false, true, 3, 3};
        const ItemStack flint{items::flint_and_steel, 1, 0, ComponentPatch::make(g.bundle.protocol, {}, {2}, {})};
        auto state = g.step({SetPlayerSlot{owner, 36, flint}, place(pos, blocks::stone()), ignite});
        require(state.players.at(0).slots[36] == flint && !g.strict->block(level, {6,65,6}).value().is_air(),
                "action succeeds without a wear write");
        g.open(state);
        const auto fragile = ComponentPatch::make(g.bundle.protocol, {{2, {std::byte{1}}}}, {},
                                                   {.max_stack_size = {}, .max_damage = 1});
        state = g.step({SetPlayerSlot{owner, 36, {items::flint_and_steel, 1, 0, fragile}},
                        place({6,65,6}, blocks::air()), ignite});
        require(state.players.at(0).slots[36].empty() && !g.strict->block(level, {6,65,6}).value().is_air(),
                "the last use breaks at the configured limit");
    }
}

CIRCUIT_TEST("component damage distinguishes absent, explicit zero and exhausted tools through recovery") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Grant g(id);
        const auto protocol = g.bundle.protocol;
        const auto overrides = ComponentPatch::make(protocol, {{1, {std::byte{1}}}, {2, {std::byte{20}}}}, {},
                                                    {.max_stack_size = 1, .max_damage = 20});
        const ItemStack plain{items::stone, 1, 0, overrides};
        ItemStack explicit_zero = plain;
        require(items::assign_damage(explicit_zero, protocol, 0) && items::has_damage(explicit_zero) &&
                !items::has_damage(plain) && explicit_zero != plain, "only the explicit stone has damage");
        auto first = g.step({SetPlayerSlot{owner, 36, plain}, WearHeld{owner, 36, items::stone, 3},
                             SetPlayerSlot{owner, 37, explicit_zero}, WearHeld{owner, 37, items::stone, 3}});
        const auto& slots = first.players.at(0).slots;
        require(slots[36] == plain && slots[37].damage == 3 && items::raw_damage(slots[37]) == 3 &&
                slots[37].components == overrides, "only the explicit damage component can change");
        g.open(first);
        const ItemStack missing{items::diamond_pickaxe, 1, 0, ComponentPatch::make(protocol, {}, {3}, {})};
        ItemStack exhausted{items::diamond_pickaxe, 1, 0, overrides};
        require(items::assign_damage(exhausted, protocol, 2147483647) && exhausted.damage == 20, "clamped for use");
        auto second = g.step({SetPlayerSlot{owner, 36, missing}, WearHeld{owner, 36, missing.item, 4},
                              SetPlayerSlot{owner, 37, exhausted}});
        require(second.players.at(0).slots[36] == missing && second.players.at(0).slots[37] == exhausted &&
                items::raw_damage(second.players.at(0).slots[37]) == 2147483647, "saved raw damage survives admission");
        g.open(second);
        auto wrong = exhausted;
        --wrong.damage;
        const auto next = g.step({SetPlayerSlot{owner, 36, wrong}, WearHeld{owner, 37, exhausted.item, 1}});
        require(next.players.at(0).slots[36] == missing && next.players.at(0).slots[37].empty() &&
                of_kind(g.strict->trace(), TraceKind::command_rejected).size() == 1,
                "reject contradictory counters and break the exhausted stack on first wear");
        g.open(next);
    }
}

CIRCUIT_TEST("component damage crafting combines distinct limits and resets the raw value in either order") {
    GameData data;
    data.special.push_back({recipes::Special::Kind::repair_item, "minecraft:repair_item"});
    for (auto protocol : {769, 772}) {
        const auto make = [protocol](std::uint16_t id, int limit, int raw) {
            auto comp = ComponentPatch::make(protocol, {{1, {std::byte{1}}}, {2, {static_cast<std::byte>(limit)}}}, {},
                                             {.max_stack_size = 1, .max_damage = limit});
            ItemStack stack{id, 1, 0, comp};
            require(items::assign_damage(stack, protocol, raw), "valid repair input");
            return stack;
        };
        const auto output = [&](ItemStack a, ItemStack b) {
            const ItemStack pair[]{a, b};
            return crafted(data, {2, 1, pair});
        };
        for (auto id : {items::diamond_pickaxe, items::stone}) {
            const auto a = make(id, 20, 21);
            const auto b = make(id, 60, 57);
            const auto made = output(a, b);
            require(made == output(b, a) && made.item == id && made.count == 1 && items::max_damage(made) == 60 &&
                    items::raw_damage(made) == 54 && !made.components.typed().max_stack_size,
                    "zero plus three plus three remaining, no copied stack-size override");
            const auto almost = make(id, 20, 17);
            require(items::raw_damage(output(a, almost)) == 16 && items::raw_damage(output(a, a)) == 19,
                    "discard excess raw damage even for two exhausted inputs");
            auto intact = make(id, 20, 0);
            require(items::raw_damage(output(intact, intact)) == 0, "retain explicit zero on non-tools");
            intact.count = 2;
            require(output(intact, a).empty(), "only single items");
        }
        const auto b = make(items::diamond_pickaxe, 20, 18);
        for (auto absent : {2, 3}) {
            const ItemStack a{b.item, 1, 0, ComponentPatch::make(protocol, {}, {static_cast<std::uint16_t>(absent)}, {})};
            require(output(a, b).empty() && output(b, a).empty(), "both maximum and damage must exist");
        }
        auto unbreakable = make(items::diamond_pickaxe, 20, 21);
        unbreakable.components = ComponentPatch::make(protocol,
            {{2, {std::byte{20}}}, {3, {std::byte{21}}}, {4, protocol == 769 ? std::vector{std::byte{1}} : std::vector<std::byte>{}}},
            {}, {.max_stack_size = {}, .max_damage = 20});
        require(items::raw_damage(output(unbreakable, b)) == 17 && output(b, unbreakable).components.added().size() == 1,
                "crafting consumes unbreakable inputs and strips the marker");
    }
}
} // namespace
