// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/vessel_use.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <array>
#include <cmath>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
constexpr PlayerKey owner{33, 77};
constexpr BlockPos target{9, 64, 2};
constexpr Vec3 feet{8.5, 64, 2.5};
constexpr auto surface = DimensionId::overworld;

struct Station {
    const VersionBundle& bundle;
    DimensionId level;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;

    explicit Station(std::string_view version, DimensionId host = surface, std::string_view rules = portal_rules)
        : bundle(**BundleRegistry::select_for_replay(version, rules)), level(host) {
        WorldDump state;
        state.entity_namespace = circuit::entity::Uuid{41, 67};
        state.next_entity_id = 1;
        open(state);
        step({ticket(7, {}, 0)});
        step({place({8, 63, 2}, blocks::stone()), place({9, 63, 2}, blocks::stone()),
              PlayerPresence{owner, feet}, PlayerMode{owner, 0}});
    }
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, {}, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, {}, &state);
        require(strict->dump() == oracle->dump(), "both engines recover the same station");
    }
    WorldDump step(std::vector<CommandBody> commands) {
        const auto actions = admit(std::move(commands), [&](std::size_t) { return level; });
        strict->advance(actions);
        oracle->advance(actions);
        const auto result = strict->dump();
        const auto other = oracle->dump();
        require(result == other && digest(result) == digest(other), "same vessel state and digest");
        require(strict->trace() == oracle->trace() && strict->events() == oracle->events() &&
                strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                "same ordered vessel use and dirty columns");
        return result;
    }
    BlockState state(std::string_view name, int fill = 0) const {
        const auto block = registry::find_block(bundle.schema.content_release, name).value();
        const std::array props{registry::Property{"level", std::to_string(fill)}};
        return BlockState::registered(fill ? registry::state_of(block, props).value() : registry::block(block).default_state);
    }
    PlayerUse click(std::uint8_t slot = 36) const {
        return {owner, slot, target, Direction::up, Direction::south, Direction::south, false, true, 3, 3};
    }
    ItemStack water(std::uint16_t item = items::potion) const {
        const std::uint16_t component = bundle.protocol == 769 ? 41 : 42;
        std::vector<std::byte> value(5);
        value[0] = std::byte{1};
        return {item, 1, 0, ComponentPatch::make(bundle.protocol, {{component, std::move(value)}}, {}, {})};
    }
    void event(VesselUse action, std::uint8_t slot = 36) const {
        const auto events = of_kind(strict->events(), TraceKind::vessel_use);
        require(events.size() == 1 && events.front().dimension == level && events.front().pos == target &&
                events.front().a == owner.hi && events.front().b == owner.lo &&
                vessel_use_data(events.front()) == VesselUseEvent{action, slot}, "one interaction in the clicked level and hand");
    }
    void none() const { require(of_kind(strict->events(), TraceKind::vessel_use).empty(), "no vessel use"); }
};

CIRCUIT_TEST("shared cooldown permits cauldron exchanges but suppresses placement, tilling and mud") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        Station w(version);
        auto command = w.click();
        command.cooling = true;
        command.wear_stream = 0;
        const auto dirt = w.state("dirt");
        for (auto item : {w.water(), ItemStack{items::iron_hoe, 1}, ItemStack{items::stone, 4}}) {
            const auto result = w.step({place(target, dirt), SetPlayerSlot{owner, 36, item}, command});
            require(state_at(result, target) == dirt && state_at(result, target.relative(Direction::up)).is_air() &&
                    result.players.at(0).slots[36] == item &&
                    of_kind(w.strict->events(), TraceKind::command_rejected).size() == 1, "no item action during cooldown");
            w.none();
        }
        const auto pot = w.state("cauldron");
        auto fill = w.step({place(target, pot), SetPlayerSlot{owner, 36, {items::water_bucket, 1}}, command});
        require(state_at(fill, target) == w.state("water_cauldron", 3) &&
                fill.players.at(0).slots[36] == ItemStack{items::bucket, 1}, "a pot accepts a cooling bucket");
        command.slot = 45;
        command.wear_stream.reset();
        const auto take = w.step({SetPlayerSlot{owner, 45, {items::glass_bottle, 1}}, command});
        require(state_at(take, target) == w.state("water_cauldron", 2) && take.players.at(0).slots[45] == w.water(),
                "an offhand bottle can still draw water");
        command.cooling = false;
        const auto ready = w.step({place(target, dirt), command});
        require(state_at(ready, target) == w.state("mud") && ready.players.at(0).slots[45].item == items::glass_bottle,
                "the first ready click can turn dirt into mud");
    }
}

CIRCUIT_TEST("drawing water from a cauldron counts both the glass bottle and the cauldron") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        Station w(version);
        const auto filled = w.step({place(target, w.state("water_cauldron", 3)),
                                    SetPlayerSlot{owner, 36, {items::glass_bottle, 2}}, w.click()});
        w.event(VesselUse::fill_bottle);
        const auto& player = filled.players.at(0);
        require(player.slots[36] == ItemStack{items::glass_bottle, 1} &&
                player.statistics.get(StatisticKind::used, "minecraft:glass_bottle") == 1 &&
                player.statistics.get(StatisticKind::custom, "minecraft:use_cauldron") == 1,
                "one bottle from the stack and one use of the block");
    }
}

CIRCUIT_TEST("cauldron exchanges cover eight fill states and all six hand containers on both protocols") {
    using enum VesselUse;
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        Station w(version);
        const std::array states{w.state("cauldron"), w.state("water_cauldron", 1), w.state("water_cauldron", 2),
                                w.state("water_cauldron", 3), w.state("lava_cauldron"), w.state("powder_snow_cauldron", 1),
                                w.state("powder_snow_cauldron", 2), w.state("powder_snow_cauldron", 3)};
        const auto glass = ItemStack{items::glass_bottle, 1};
        const auto bottle = w.water();
        const auto empty = ItemStack{items::bucket, 1};
        for (std::size_t i = 0; i < states.size(); ++i) {
            const auto use = [&](ItemStack held, std::size_t next, ItemStack expected, VesselUse action = {}) {
                const auto result = w.step({place(target, states[i]), SetPlayerSlot{owner, 36, held}, w.click()});
                require(state_at(result, target) == states[next] && result.players.at(0).slots[36] == expected,
                        "exact fill level and returned container");
                if (action == VesselUse{}) w.none();
                else w.event(action);
            };
            if (i >= 1 && i <= 3) use(glass, i - 1, bottle, fill_bottle);
            else use(glass, i, glass);
            if (i < 3) use(bottle, i + 1, glass, empty_bottle);
            else use(bottle, i, bottle);
            if (i == 3) use(empty, 0, {items::water_bucket, 1}, take_water);
            else if (i == 4) use(empty, 0, {items::lava_bucket, 1}, take_lava);
            else if (i == 7) use(empty, 0, {items::powder_snow_bucket, 1}, take_snow);
            else use(empty, i, empty);
            use({items::water_bucket, 1}, 3, empty, pour_water);
            use({items::lava_bucket, 1}, 4, empty, pour_lava);
            use({items::powder_snow_bucket, 1}, 7, empty, pour_snow);
        }
    }
}

CIRCUIT_TEST("cauldron sneak, submersion and adventure restrictions distinguish block use from making mud") {
    using enum VesselUse;
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        Station w(version);
        const auto empty = w.state("cauldron");
        auto click = w.click(45);
        click.sneaking = true;
        w.step({place(target, empty), SetPlayerSlot{owner, 45, w.water()}, click});
        w.none();
        for (const auto name : {"dirt", "coarse_dirt", "rooted_dirt"}) {
            for (const auto item : {items::potion, items::splash_potion, items::lingering_potion}) {
                const auto result = w.step({place(target, w.state(name)), SetPlayerSlot{owner, 45, w.water(item)}, click});
                require(state_at(result, target) == w.state("mud") && result.players.at(0).slots[45] == ItemStack{items::glass_bottle, 1},
                        "all forms of plain water make mud while sneaking");
                w.event(mud, 45);
            }
        }
        click.sneaking = false;
        click.face = Direction::down;
        w.step({place(target, w.state("dirt")), SetPlayerSlot{owner, 45, w.water()}, click});
        w.none();
        click.face = Direction::north;
        w.step({PlayerMode{owner, 2, true}, click});
        w.none();
        w.step({place(target, empty), click});
        w.event(empty_bottle, 45);
        w.step({PlayerMode{owner, 0}, place(target, empty), SetPlayerSlot{owner, 45, w.water(items::splash_potion)}, click});
        w.none();
        for (const auto item : {items::lava_bucket, items::powder_snow_bucket, items::water_bucket}) {
            const auto result = w.step({place(target, empty), place(target.relative(Direction::up), blocks::water_source()),
                                        SetPlayerSlot{owner, 45, {item, 1}}, click});
            if (item == items::water_bucket) w.event(pour_water, 45);
            else {
                w.none();
                require(state_at(result, target) == empty && result.players.at(0).slots[45].item == item, "underwater refusal");
            }
        }
        Station old(version, surface, player_rules);
        old.step({place(target, empty), SetPlayerSlot{owner, 36, old.water()}, old.click()});
        old.none();
    }
}

CIRCUIT_TEST("cauldron overflow reserves an identity and recovers the complete water bottle in each level") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"})
        for (const auto host : {surface, DimensionId::the_nether, DimensionId::the_end}) {
            Station w(version, host);
            std::vector<CommandBody> setup{place(target, w.state("water_cauldron", 3)),
                                            PlayerMove{owner, feet, 0, 30, true}};
            for (std::uint8_t i = 9; i < offhand_slot; ++i)
                setup.emplace_back(SetPlayerSlot{owner, i, {items::stone, 64}});
            setup.emplace_back(SetPlayerSlot{owner, offhand_slot, {items::glass_bottle, 3}});
            const auto before = w.step(std::move(setup));
            auto exhausted = before;
            exhausted.next_entity_id = UINT64_MAX;
            w.open(exhausted);
            const auto blocked = w.step({PlayerPresence{owner, feet}, w.click(45)});
            w.none();
            require(blocked.players.at(0).slots[45] == ItemStack{items::glass_bottle, 3} &&
                    state_at(blocked, target, host) == w.state("water_cauldron", 3) &&
                    blocked.level(host).entities.empty(), "no partial exchange when the return cannot be placed");
            require(!blocked.players.at(0).statistics.get(StatisticKind::used, "minecraft:glass_bottle"),
                    "a refused draw does not use a bottle");
            w.open(before);
            const auto after = w.step({PlayerPresence{owner, feet}, PlayerMove{owner, feet, 0, 30, true}, w.click(45)});
            w.event(VesselUse::fill_bottle, 45);
            const auto& stats = after.players.at(0).statistics;
            require(stats.get(StatisticKind::used, "minecraft:glass_bottle") == 1 &&
                    stats.get(StatisticKind::custom, "minecraft:use_cauldron") == 1, "one bottle and one cauldron use");
            const auto& slots = after.players.at(0).slots;
            require(slots[45] == ItemStack{items::glass_bottle, 2} && after.level(host).entities.size() == 1 &&
                    state_at(after, target, host) == w.state("water_cauldron", 2), "one bottle and one level spent");
            for (int i = 9; i < 45; ++i) require(slots[i] == ItemStack{items::stone, 64}, "no displaced stacks");
            const auto birth = w.strict->appearance(host, {1}).value();
            require(birth.kind == EntityKind::item && birth.item().stack == w.water() && birth.item().pickup_delay == 40 &&
                    birth.position == Vec3{feet.x, feet.y + double(1.62f) - 0.3f, feet.z} &&
                    std::abs(birth.velocity.x) < .021 && birth.velocity.z > .239 && birth.velocity.z < .281 &&
                    birth.velocity.y > -.151 && birth.velocity.y < .051, "the surplus leaves the owner's hand");
            if (host != surface) require(after.overworld().entities.empty(), "no cross-level item");
            w.open(after);
            require(w.strict->entity(host, {1})->item().stack == w.water() && w.strict->player(owner)->slots[45] == slots[45],
                    "the complete dropped stack survives recovery");
        }
}

CIRCUIT_TEST("cauldron use respects reach, hand selection, mode changes and creative output identity") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        Station w(version);
        const auto empty = w.state("cauldron");
        auto click = w.click();
        click.reach = 2;
        w.step({place(target, empty), SetPlayerSlot{owner, 36, w.water()}, SetPlayerSlot{owner, 37, w.water()}, click, w.click(37)});
        w.none();
        click.reach = 3;
        w.step({PlayerMode{owner, 1}, click});
        w.none();
        click.survival = false;
        const auto tagged = named(items::glass_bottle, 1, "keep", 0, w.bundle.protocol);
        const auto result = w.step({SetPlayerSlot{owner, 37, tagged}, click, click, click, click});
        const auto& slots = result.players.at(0).slots;
        require(slots[36] == w.water() && slots[37] == tagged && slots[38] == ItemStack{items::glass_bottle, 1} &&
                slots[39].empty() && state_at(result, target) == w.state("water_cauldron", 3) &&
                of_kind(w.strict->events(), TraceKind::vessel_use).size() == 3, "a missing creative output is added exactly once");
        const auto box = named(items::red_shulker_box, 1, "cargo", 0, w.bundle.protocol);
        auto cleaned = box;
        cleaned.item = items::shulker_box;
        const auto washed = w.step({SetPlayerSlot{owner, 36, box}, click, click});
        require(washed.players.at(0).slots[36] == box && washed.players.at(0).slots[39] == cleaned &&
                washed.players.at(0).slots[40] == cleaned && state_at(washed, target) == w.state("water_cauldron", 1),
                "each box wash returns a separate copy with its components");
        w.step({PlayerMode{owner, 3}, click});
        w.none();
    }
}
} // namespace
