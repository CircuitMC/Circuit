// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/container_use.hpp>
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

struct Source {
    const VersionBundle& bundle;
    DimensionId level;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;

    explicit Source(std::string_view version, DimensionId host = surface, std::string_view rules = portal_rules)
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
        require(result == other && digest(result) == digest(other), "same source state and digest");
        require(strict->trace() == oracle->trace() && strict->events() == oracle->events() &&
                strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                "same ordered source use and dirty columns");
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
    BlockState hive(bool full = true, std::string_view name = "beehive") const {
        const auto block = registry::find_block(bundle.schema.content_release, name).value();
        const std::array props{registry::Property{"facing", "south"}, registry::Property{"honey_level", full ? "5" : "0"}};
        return BlockState::registered(registry::state_of(block, props).value());
    }
    PlayerUseItem use(std::uint8_t slot = 36, bool survival = true, float pitch = 40) const {
        return {owner, slot, {}, -90, pitch, survival ? 4.5 : 5., survival, {}, true};
    }
    void event(ContainerUse action, std::uint8_t slot = 36, bool broken = false, BlockPos at = target) const {
        const auto events = of_kind(strict->events(), TraceKind::container_use);
        const auto pos = action >= ContainerUse::pour_water ? Vec3{at.x + .5, at.y + .5, at.z + .5} : feet;
        require(events.size() == 1 && events.front().dimension == level && events.front().pos == at &&
                events.front().a == owner.hi && events.front().b == owner.lo &&
                container_use_data(events.front()) == ContainerUseEvent{action, slot, pos, broken}, "single recorded use");
    }
    void none() const { require(of_kind(strict->events(), TraceKind::container_use).empty(), "no recorded use"); }
};

CIRCUIT_TEST("a bucket counts one use for drawing water and none for a miss") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        Source w(version);
        const auto miss = w.step({SetPlayerSlot{owner, 36, {items::bucket, 1}}, w.use(36, true, -90)});
        w.none();
        require(!miss.players.at(0).statistics.get(StatisticKind::used, "minecraft:bucket"), "empty sky");
        const auto filled = w.step({place(target, blocks::water_source()), w.use()});
        w.event(ContainerUse::take_water);
        const auto& player = filled.players.at(0);
        require(player.slots[36] == ItemStack{items::water_bucket, 1} &&
                player.statistics.get(StatisticKind::used, "minecraft:bucket") == 1 &&
                !player.statistics.get(StatisticKind::used, "minecraft:water_bucket"), "count the original hand");
    }
}

CIRCUIT_TEST("source and hive direct uses distinguish replenishment, collection and pouring") {
    using enum ContainerUse;
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        Source w(version);
        const auto snow = w.state("powder_snow");
        const auto water = blocks::water_source();
        const auto lava = lava_source();
        const auto repeat = w.step({place(target, water), SetPlayerSlot{owner, 45, {items::glass_bottle, 3}},
                                    w.use(45), w.use(45), w.use(45)});
        require(state_at(repeat, target) == water && of_kind(w.strict->events(), TraceKind::container_use).size() == 3 &&
                std::ranges::count(repeat.players.at(0).slots, w.water()) == 3 &&
                repeat.players.at(0).slots[45] == w.water(), "one bottle per accepted input, no depletion");
        const auto take = [&](BlockState source, ContainerUse action, std::uint16_t result) {
            const auto after = w.step({place(target, source), SetPlayerSlot{owner, 36, {items::bucket, 1}}, w.use()});
            w.event(action);
            require(state_at(after, target).is_air() && after.players.at(0).slots[36] == ItemStack{result, 1},
                    "bucket removes the source and returns the corresponding material");
            const auto events = of_kind(w.strict->events(), TraceKind::level_event);
            if (source == snow)
                require(events.size() == 1 && events[0].a == 2001 && events[0].b == snow.raw() &&
                        events[0].key.seq < of_kind(w.strict->events(), TraceKind::container_use)[0].key.seq,
                        "snow break precedes the collection");
        };
        take(water, take_water, items::water_bucket);
        take(lava, take_lava, items::lava_bucket);
        take(snow, take_snow, items::powder_snow_bucket);
        const auto above = target.relative(Direction::up);
        const auto obscured = w.step({place(target, snow), place(above, blocks::stone()),
                                      SetPlayerSlot{owner, 36, {items::bucket, 1}}, w.use()});
        w.none();
        require(state_at(obscured, target) == snow && obscured.players.at(0).slots[36] == ItemStack{items::bucket, 1},
                "solid geometry still blocks the bucket ray");
        w.step({place(above, blocks::air())});
        const auto pour = [&](BlockState source, ContainerUse action, std::uint16_t held) {
            const auto after = w.step({place(target, blocks::air()), SetPlayerSlot{owner, 36, {held, 1}}, w.use(36, true, 58)});
            w.event(action);
            require(state_at(after, target) == source && after.players.at(0).slots[36] == ItemStack{items::bucket, 1},
                    "a filled bucket returns the empty bucket");
        };
        pour(water, pour_water, items::water_bucket);
        pour(lava, pour_lava, items::lava_bucket);
        Source nether(version, DimensionId::the_nether);
        const auto dry = nether.step({SetPlayerSlot{owner, 36, {items::water_bucket, 1}}, nether.use(36, true, 58)});
        nether.event(evaporate);
        require(state_at(dry, target, nether.level).is_air() && dry.players.at(0).slots[36] == ItemStack{items::bucket, 1},
                "water evaporates without placing a fluid");
    }
}

CIRCUIT_TEST("source and hive collection respects mode, hand selection and directed powder snow placement") {
    using enum ContainerUse;
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        Source w(version);
        auto click = w.click(45);
        click.survival = false;
        const auto creative = w.step({PlayerMode{owner, 1}, place(target, blocks::water_source()),
                                     SetPlayerSlot{owner, 45, {items::glass_bottle, 2}}, w.use(45, false), w.use(45, false)});
        require(creative.players.at(0).slots[45] == ItemStack{items::glass_bottle, 2} &&
                std::ranges::count(creative.players.at(0).slots, w.water()) == 1, "creative water supplies one copy");
        const auto honey = w.step({place(target, w.hive()), click});
        w.event(bottle_honey, 45);
        require(honey.players.at(0).slots[45] == ItemStack{items::glass_bottle, 1} &&
                std::ranges::count(honey.players.at(0).slots, ItemStack{items::honey_bottle, 1}) == 1 &&
                state_at(honey, target) == w.hive(false), "honey costs glass even in creative");
        w.step({PlayerMode{owner, 2, true}, place(target, blocks::water_source()), w.use(45, false)});
        w.none();
        w.step({SetPlayerSlot{owner, 37, {items::glass_bottle, 1}}, w.use(37)});
        w.none();
        w.step({SetPlayerSlot{owner, 36, {items::bucket, 1}}, w.use()});
        w.none();
        w.step({w.use(45)});
        w.event(bottle_water, 45);
        const auto placed = w.step({PlayerMode{owner, 0}, place(target, blocks::stone()),
                                    SetPlayerSlot{owner, 45, {items::powder_snow_bucket, 1}}, w.click(45)});
        const auto up = target.relative(Direction::up);
        w.event(place_snow, 45, false, up);
        require(state_at(placed, up) == w.state("powder_snow") && placed.players.at(0).slots[45] == ItemStack{items::bucket, 1},
                "the clicked face selects the adjacent snow cell");
        auto down = w.click(45);
        down.face = Direction::down;
        const auto refused = w.step({SetPlayerSlot{owner, 45, {items::powder_snow_bucket, 1}}, down});
        w.none();
        require(refused.players.at(0).slots[45] == ItemStack{items::powder_snow_bucket, 1}, "solid support blocks placement");
        for (auto face : {Direction::up, Direction::north, Direction::south}) {
            auto side = w.click(45);
            side.face = face;
            const auto submerged = w.step({place(target, w.state("cauldron")), place(up, blocks::water_source()), side});
            w.none();
            require(submerged.players.at(0).slots[45] == ItemStack{items::powder_snow_bucket, 1} &&
                    state_at(submerged, up) == blocks::water_source() && state_at(submerged, target) == w.state("cauldron") &&
                    state_at(submerged, target.relative(face)) != w.state("powder_snow"),
                    "a refused cauldron use cannot place snow alongside or above it");
        }
    }
}

CIRCUIT_TEST("source and hive shears respect drop rules, breakage and reserved entity identities") {
    using enum ContainerUse;
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        Source w(version);
        const auto full = w.hive(true, "bee_nest");
        const auto empty = w.hive(false, "bee_nest");
        const auto before = w.step({place(target, full), SetPlayerSlot{owner, 45, {items::shears, 1, 237}}});
        auto scarce = before;
        scarce.next_entity_id = UINT64_MAX;
        w.open(scarce);
        const auto idle = w.step({PlayerPresence{owner, feet}, w.click(45)});
        w.none();
        require(state_at(idle, target) == full && idle.players.at(0).slots[45].damage == 237, "reserve before wear");
        const auto no_drops = w.step({SetGameRule{"doTileDrops", 0}, w.click(45)});
        w.event(shear_hive, 45, true);
        require(state_at(no_drops, target) == empty && no_drops.players.at(0).slots[45].empty() &&
                no_drops.overworld().entities.empty(), "breaking shears need no identity when drops are disabled");
        w.open(before);
        auto spared = w.click(45);
        spared.spared = true;
        const auto normal = w.step({PlayerPresence{owner, feet}, spared});
        w.event(shear_hive, 45);
        require(state_at(normal, target) == empty && normal.players.at(0).slots[45].damage == 237 &&
                normal.overworld().entities.size() == 1 &&
                w.strict->appearance(surface, {1})->item().stack == ItemStack{*items::by_name("minecraft:honeycomb"), 3},
                "one three-comb bundle, no wear on a spared use");
    }
}
CIRCUIT_TEST("source and hive overflow reserves an identity and recovers the complete water bottle in each level") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"})
        for (const auto host : {surface, DimensionId::the_nether, DimensionId::the_end}) {
            Source w(version, host);
            std::vector<CommandBody> setup{place(target, blocks::water_source()),
                                            PlayerMove{owner, feet, 0, 30, true}};
            for (std::uint8_t i = 9; i < offhand_slot; ++i)
                setup.emplace_back(SetPlayerSlot{owner, i, {items::stone, 64}});
            setup.emplace_back(SetPlayerSlot{owner, offhand_slot, {items::glass_bottle, 3}});
            const auto before = w.step(std::move(setup));
            auto exhausted = before;
            exhausted.next_entity_id = UINT64_MAX;
            w.open(exhausted);
            const auto blocked = w.step({PlayerPresence{owner, feet}, w.use(45)});
            w.none();
            require(blocked.players.at(0).slots[45] == ItemStack{items::glass_bottle, 3} &&
                    state_at(blocked, target, host) == blocks::water_source() &&
                    blocked.level(host).entities.empty(), "no partial exchange when the return cannot be placed");
            w.open(before);
            const auto after = w.step({PlayerPresence{owner, feet}, PlayerMove{owner, feet, 0, 30, true}, w.use(45)});
            w.event(ContainerUse::bottle_water, 45);
            const auto& slots = after.players.at(0).slots;
            require(slots[45] == ItemStack{items::glass_bottle, 2} && after.level(host).entities.size() == 1 &&
                    state_at(after, target, host) == blocks::water_source(), "one glass spent and the source retained");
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

} // namespace
