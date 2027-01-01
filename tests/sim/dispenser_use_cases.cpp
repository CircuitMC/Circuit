// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/contracts/dispenser_action.hpp>

namespace circuit::test::dispenser {
namespace {
constexpr auto facing = Direction::east;
constexpr BlockPos pos{6, 10, 6};
constexpr auto front = pos.relative(facing);
constexpr auto surface = DimensionId::overworld;

BlockState state(const Rack& rack, std::string_view name, std::vector<registry::Property> properties = {}) {
    const auto block = registry::find_block(rack.bundle.schema.content_release, name).value();
    const auto value = properties.empty() ? registry::block(block).default_state : registry::state_of(block, properties).value();
    return BlockState::registered(value);
}

BlockState hive(const Rack& rack, bool full) {
    return state(rack, "beehive", {{"facing", "north"}, {"honey_level", full ? "5" : "0"}});
}

ItemStack water(const Rack& rack) {
    const std::uint16_t type = rack.bundle.protocol == 769 ? 41 : 42;
    std::vector<std::byte> value(5);
    value.front() = std::byte{1};
    return {items::potion, 1, 0, ComponentPatch::make(rack.bundle.protocol, {{type, std::move(value)}}, {}, {})};
}

WorldDump run(Rack& rack, BlockState target, ItemStack stack, bool full = false, bool exhausted = false,
              std::uint64_t next = 0) {
    std::vector<CommandBody> setup{place(pos, blocks::dispenser(facing))};
    if (!target.is_air()) setup.push_back(place(front, target));
    for (std::uint8_t i = 0; i < (full ? 9 : 1); ++i) setup.push_back(InsertItem{pos, i, stack});
    rack.step(std::move(setup));
    rack.step({place(pos.relative(Direction::west), blocks::redstone_block())});
    rack.step();
    auto armed = rack.step();
    if (next) armed.next_entity_id = next;
    if (exhausted) armed.next_entity_id = UINT64_MAX;
    rack.open(armed);
    return rack.step();
}

ItemStack slot(const WorldDump& world, std::size_t index, DimensionId level = surface) {
    for (const auto& [where, machine] : world.level(level).block_entities)
        if (where == pos) return machine.slots.at(index);
    throw std::logic_error("dispenser missing after pulse");
}

void effects(const Rack& rack, std::vector<int> expected, std::optional<DispenserAction> sound = {}) {
    std::vector<int> seen;
    for (const auto& e : rack.strict->trace()) {
        if (e.kind == TraceKind::level_event) {
            require(e.dimension == rack.level && e.key.phase == Phase::block_ticks, "block tick effects");
            const bool target = e.a == 2001 || e.a == 3003;
            require(e.pos == (target ? front : pos), "target vs dispenser");
            if (e.a == 2000) require(e.b == std::to_underlying(facing), "smoke direction");
            seen.push_back(static_cast<int>(e.a));
        }
        if (e.kind == TraceKind::dispenser_action) {
            require(sound && dispenser_action(e) == sound && e.dimension == rack.level && seen.empty() &&
                    e.pos == (*sound == DispenserAction::mud ? pos : front), "single effect before sound and smoke");
            sound.reset();
        }
    }
    require(!sound && seen == expected, "complete dispenser action sequence");
}

CIRCUIT_TEST("dispenser action needs an entity id for ejection and priming but not for transfers") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Rack rack(game, surface);
        const auto start = rack.strict->dump();
        for (auto item : {items::stone, items::minecart, items::tnt, items::flint_and_steel}) {
            rack.open(start);
            const auto target = item == items::flint_and_steel ? state(rack, "tnt") : blocks::air();
            const ItemStack stack{item, 1};
            const auto world = run(rack, target, stack, false, true);
            require(slot(world, 0) == stack && state_at(world, front) == target && world.overworld().entities.empty(),
                    "no debit, wear or priming without an id");
            effects(rack, {});
        }
        for (bool transfer : {false, true}) {
            rack.open(start);
            rack.step({place(pos, blocks::dispenser(facing, true)), insert(pos, 0, items::stone, 2),
                       place(front, transfer ? blocks::chest() : blocks::air())});
            rack.step({place(pos.relative(Direction::west), blocks::redstone_block())});
            rack.step();
            auto armed = rack.step();
            armed.next_entity_id = UINT64_MAX;
            rack.open(armed);
            const auto world = rack.step();
            require(slot(world, 0).count == (transfer ? 1 : 2) && world.overworld().entities.empty(),
                    "only the transfer can spend an item");
            if (transfer) {
                const auto* chest = block_entity_at(world, front);
                require(chest && chest->slots.front() == ItemStack{items::stone, 1}, "one item delivered");
            }
            effects(rack, {});
        }
    }
}

CIRCUIT_TEST("dispenser action returns bottles, overflows once and leaves a full hive intact without an id") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const ItemStack glass{items::glass_bottle, 3};
        Rack fill(game, surface);
        const auto result = run(fill, blocks::water_source(), glass);
        require(state_at(result, front) == blocks::water_source() &&
                slot(result, 0) == ItemStack{items::glass_bottle, 2} && slot(result, 1) == water(fill),
                "return to first free slot without taking the water");
        effects(fill, {1000, 2000});

        for (bool exhausted : {false, true}) {
            Rack honey(game, surface);
            const auto world = run(honey, hive(honey, true), glass, true, exhausted);
            require(state_at(world, front) == hive(honey, exhausted), "honey and the debit commit together");
            int total{};
            for (int i = 0; i < 9; ++i) total += slot(world, i).count;
            require(total == (exhausted ? 27 : 26), "full dispenser debit");
            if (exhausted) {
                effects(honey, {});
                require(world.level(surface).entities.empty(), "no stray returns");
            } else {
                effects(honey, {1000, 2000, 1000, 2000});
                const auto item = honey.strict->appearance(surface, {1});
                require(item && item->item().stack == ItemStack{items::honey_bottle, 1}, "one overflow bottle");
                const auto next = honey.step();
                honey.open(world);
                require(honey.step() == next, "ejected remainder survives cold replay");
            }
        }
        Rack legacy(game, surface, player_rules);
        const auto idle = run(legacy, blocks::water_source(), glass);
        require(slot(idle, 0) == glass && slot(idle, 1).empty(), "older rules retain the bottle at a water target");
        effects(legacy, {});
    }
}

CIRCUIT_TEST("dispenser action mud, wax, shearing and anchor charging debit only on the matching outcome") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto dirt : {"dirt", "coarse_dirt", "rooted_dirt"}) {
            Rack rack(game, surface);
            const auto mud = run(rack, state(rack, dirt), water(rack));
            require(state_at(mud, front) == state(rack, "mud") && slot(mud, 0) == ItemStack{items::glass_bottle, 1},
                    "water becomes mud and returns the glass");
            effects(rack, {1000, 2000}, DispenserAction::mud);
        }
        constexpr auto comb = items::honeycomb;
        Rack wax(game, surface);
        const auto coated = run(wax, state(wax, "copper_block"), {comb, 2});
        require(state_at(coated, front) == state(wax, "waxed_copper_block") && slot(coated, 0) == ItemStack{comb, 1},
                "one honeycomb coats one copper block");
        effects(wax, {3003, 1000, 2000});
        Rack shear(game, surface);
        const auto cut = run(shear, hive(shear, true), {items::shears, 1});
        require(state_at(cut, front) == hive(shear, false) && slot(cut, 0).damage == 1 &&
                shear.strict->appearance(surface, {1})->item().stack == ItemStack{comb, 3}, "shears take three combs");
        effects(shear, {1000, 2000}, DispenserAction::shear_hive);

        constexpr auto glow = items::glowstone;
        for (bool full : {false, true}) {
            Rack rack(game, DimensionId::the_nether);
            const auto target = state(rack, "respawn_anchor", {{"charges", full ? "4" : "3"}});
            const auto world = run(rack, target, {glow, 2});
            require(state_at(world, front, rack.level) == state(rack, "respawn_anchor", {{"charges", "4"}}) &&
                    slot(world, 0, rack.level).count == (full ? 2 : 1), "never charge a full anchor");
            if (full) effects(rack, {1001, 2000});
            else effects(rack, {1000, 2000}, DispenserAction::charge_anchor);
        }
    }
}

CIRCUIT_TEST("dispenser action bucket sounds distinguish evaporation, snow removal and fallback ejection") {
    using enum DispenserAction;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (const auto host : {surface, DimensionId::the_nether, DimensionId::the_end}) {
            for (auto id : {items::water_bucket, items::lava_bucket, items::powder_snow_bucket}) {
                Rack rack(game, host);
                const bool vapor = id == items::water_bucket && host == DimensionId::the_nether;
                const auto poured = id == items::powder_snow_bucket ? state(rack, "powder_snow") :
                                    id == items::lava_bucket ? lava_source() :
                                    vapor ? blocks::air() : blocks::water_source();
                const auto world = run(rack, blocks::air(), {id, 1});
                require(state_at(world, front, host) == poured && slot(world, 0, host) == ItemStack{items::bucket, 1},
                        "filled bucket returns empty and changes only its target");
                effects(rack, {1000, 2000}, vapor ? evaporate : id == items::water_bucket ? pour_water :
                                            id == items::lava_bucket ? pour_lava : place_snow);
            }
        }
        Rack take(game, surface);
        const auto removed = run(take, state(take, "powder_snow"), {items::bucket, 3});
        require(state_at(removed, front).is_air() && slot(removed, 0) == ItemStack{items::bucket, 2} &&
                slot(removed, 1) == ItemStack{items::powder_snow_bucket, 1}, "take snow into a stacked bucket");
        effects(take, {2001, 1000, 2000});

        for (auto id : {items::glass_bottle, items::powder_snow_bucket, items::water_bucket, items::potion}) {
            Rack blocked(game, surface);
            const auto stack = id == items::potion ? water(blocked) : ItemStack{id, 1};
            const auto refused = run(blocked, blocks::stone(), stack);
            const auto output = blocked.strict->appearance(surface, {1});
            require(output && output->item().stack == stack && state_at(refused, front) == blocks::stone() &&
                    slot(refused, 0).empty(), "eject exactly the intact item when blocked");
            if (id == items::glass_bottle) effects(blocked, {1001, 2000});
            else effects(blocked, {1000, 2000, 1000, 2000});
        }
    }
}

std::shared_ptr<GameData> release_data() {
    auto data = std::make_shared<GameData>();
    data->load_fish_bucket = [](const ItemStack& held, EntityKind& kind, FishPayload& body,
                                ComponentPatch&, std::uint32_t& mask) {
        const auto species = fish_bucket_kind(held.item);
        if (!species) return false;
        kind = *species;
        body.health = 1.5f;
        body.from_bucket = body.no_ai = true;
        body.variant = kind == EntityKind::salmon ? 2 : 0;
        mask = 0;
        return true;
    };
    return data;
}

CIRCUIT_TEST("dispenser action releases fish through source water, plants, slabs and evaporation") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto host : {surface, DimensionId::the_nether, DimensionId::the_end}) {
            Rack rack(game, host);
            rack.options.data = release_data();
            for (auto item : {items::cod_bucket, items::tropical_fish_bucket, items::salmon_bucket, items::pufferfish_bucket}) {
                const auto start = rack.strict->dump();
                const bool hot = host == DimensionId::the_nether;
                const auto target = item == items::salmon_bucket ? blocks::water_source() : blocks::air();
                const auto result = run(rack, target, {item, 1});
                require(slot(result, 0, host) == ItemStack{items::bucket, 1} &&
                        state_at(result, front, host) == (hot ? target : blocks::water_source()), "bucket and water");
                const auto fish = rack.strict->appearance(host, {1});
                require(fish && fish->kind == *fish_bucket_kind(item) && fish->fish().health == 1.5f &&
                        fish->fish().from_bucket && fish->fish().no_ai &&
                        fish->position == Vec3{7.5, 10, 6.5}, "one centered fish with its data");
                const auto events = rack.strict->events();
                const auto cue = std::ranges::find(events, TraceKind::fish_released, &TraceRecord::kind);
                require(cue != events.end() && cue - events.begin() >= 3 &&
                        fish_release_appearance(std::span{events}.subspan(cue - events.begin() - 3, 4)) &&
                        !cue->a && !cue->b && cue->c == 1 && cue->dimension == host, "automatic release has no player");
                effects(rack, {1000, 2000}, hot ? std::optional{DispenserAction::evaporate} : std::nullopt);
                const auto next = rack.step();
                rack.open(result);
                require(rack.step() == next, "reload keeps one fish without an extra release");
                rack.open(start);
            }
        }
        Rack rack(game, surface);
        rack.options.data = release_data();
        const auto before = rack.strict->dump();
        const auto slab = [&](bool wet) {
            return state(rack, "oak_slab", {{"type", "bottom"}, {"waterlogged", wet ? "true" : "false"}});
        };
        rack.step({place(front.relative(Direction::down), blocks::stone())});
        const auto supported = rack.strict->dump();
        const auto plant = state(rack, "seagrass");
        for (const auto here : {slab(false), slab(true), plant, lava_source(), state(rack, "powder_snow")}) {
            rack.open(supported);
            const auto result = run(rack, here, {items::cod_bucket, 1});
            const auto poured = here == plant ? plant : here == slab(false) || here == slab(true) ? slab(true) : blocks::water_source();
            const auto fish = rack.strict->appearance(surface, {1});
            require(state_at(result, front) == poured && slot(result, 0).item == items::bucket &&
                    fish && fish->kind == EntityKind::cod, "apply water before the birth");
            if (here == state(rack, "powder_snow")) effects(rack, {2001, 1000, 2000});
            else effects(rack, {1000, 2000});
        }
        rack.open(before);
        rack.step({place(front.relative(Direction::down), state(rack, "grass_block"))});
        const auto cleared = run(rack, state(rack, "short_grass"), {items::cod_bucket, 1});
        require(state_at(cleared, front) == blocks::water_source(), "a fish bucket breaks the plant first");
        effects(rack, {2001, 1000, 2000});
        rack.open(before);
        const auto intact = named(items::salmon_bucket, 1, "river", 0, rack.bundle.protocol);
        const auto blocked = run(rack, blocks::stone(), intact);
        const auto item = rack.strict->appearance(surface, {1});
        require(item && item->kind == EntityKind::item && item->item().stack == intact &&
                slot(blocked, 0).empty() && state_at(blocked, front) == blocks::stone(), "eject a sealed bucket");
        effects(rack, {1000, 2000, 1000, 2000});
    }
}

CIRCUIT_TEST("dispenser action checks every fish and remainder identity before changing water") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Rack rack(game, surface);
        const auto start = rack.strict->dump();
        const auto patch = ComponentPatch::make(rack.bundle.protocol, {{1, {std::byte{4}}}}, {},
                                                 {.max_stack_size = 4, .max_damage = {}});
        const ItemStack stacked{items::cod_bucket, 2, 0, patch};
        const ItemStack empty{items::bucket, 1};
        const auto unsupported = run(rack, blocks::air(), stacked);
        require(slot(unsupported, 0) == stacked && state_at(unsupported, front).is_air(), "missing codec");
        effects(rack, {});
        rack.options.data = release_data();
        rack.open(start);
        const auto refused = run(rack, blocks::air(), stacked, true, false, UINT64_MAX - 1);
        require(state_at(refused, front).is_air() && refused.level(surface).entities.empty(), "no half release");
        for (int i = 0; i < 9; ++i) require(slot(refused, i) == stacked, "all nine slots retain their items");
        effects(rack, {});
        rack.open(start);
        const auto spare = run(rack, blocks::air(), stacked);
        require(slot(spare, 0) == ItemStack{items::cod_bucket, 1, 0, patch} && slot(spare, 1) == empty,
                "preserve the component on the remaining filled bucket");
        effects(rack, {1000, 2000});
        rack.open(start);
        const auto full = run(rack, blocks::air(), stacked, true);
        const auto fish = rack.strict->appearance(surface, {1});
        const auto back = rack.strict->appearance(surface, {2});
        require(fish && fish->kind == EntityKind::cod && back && back->kind == EntityKind::item &&
                back->item().stack == empty && state_at(full, front) == blocks::water_source(), "fish before overflow");
        effects(rack, {1000, 2000, 1000, 2000});
        Rack old(game, surface, player_rules);
        old.options.data = release_data();
        const auto legacy = run(old, blocks::air(), {items::cod_bucket, 1});
        require(slot(legacy, 0).item == items::cod_bucket && state_at(legacy, front).is_air(), "old rule keeps fish");
        effects(old, {});
    }
}

CIRCUIT_TEST("dispenser action sets a shulker lid by support and retains the box on obstruction") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Rack rack(game, surface);
        const auto start = rack.strict->dump();
        const ItemStack box{items::by_name("minecraft:blue_shulker_box").value(), 1};
        for (const auto support : {blocks::air(), blocks::water_source(), blocks::stone()}) {
            rack.open(start);
            if (!support.is_air()) rack.step({place(front.relative(Direction::down), support)});
            const auto result = run(rack, blocks::air(), box);
            const auto expected = blocks::shulker_box(support.is_air() ? facing : Direction::up, 12);
            require(state_at(result, front) == expected && slot(result, 0).empty(), "an upward lid on any support");
            effects(rack, {1000, 2000}, DispenserAction::place_shulker);
        }
        for (bool spectator : {false, true}) {
            rack.open(start);
            rack.step({PlayerPresence{{35, 81}, {7.5, 10, 6.5}, spectator}});
            const auto outcome = run(rack, blocks::air(), box);
            require(state_at(outcome, front) == (spectator ? blocks::shulker_box(facing, 12) : blocks::air()) &&
                    slot(outcome, 0).empty() == spectator, "a spectator does not obstruct placement");
            if (spectator) effects(rack, {1000, 2000}, DispenserAction::place_shulker);
            else effects(rack, {1001, 2000});
        }
        for (const auto obstacle : {blocks::stone(), state(rack, "powder_snow"), state(rack, "snow", {{"layers", "3"}})}) {
            rack.open(start);
            rack.step({place(front.relative(Direction::down), blocks::stone())});
            const auto blocked = run(rack, obstacle, box);
            require(state_at(blocked, front) == obstacle && slot(blocked, 0) == box &&
                    blocked.level(surface).entities.empty(), "retain the box without ejection");
            effects(rack, {1001, 2000});
        }
        rack.open(start);
        rack.step({place(front.relative(Direction::down), blocks::stone())});
        const auto one = run(rack, state(rack, "snow"), box);
        require(state_at(one, front) == blocks::shulker_box(Direction::up, 12), "single snow layer replaced");
        effects(rack, {1000, 2000}, DispenserAction::place_shulker);
        Rack old(game, surface, player_rules);
        const auto retained = run(old, blocks::air(), box);
        require(slot(retained, 0) == box && state_at(retained, front).is_air(), "legacy retains box");
        effects(old, {});
    }
}

CIRCUIT_TEST("dispenser action restores sparse shulker contents and keeps unknown payloads intact") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Rack rack(game, DimensionId::the_end);
        const auto start = rack.strict->dump();
        const auto box = named(items::by_name("minecraft:yellow_shulker_box").value(), 1, "gold", 0, rack.bundle.protocol);
        const ItemStack iron{items::iron_ingot, 9};
        for (bool invalid : {true, false}) {
            auto data = std::make_shared<GameData>();
            data->container_of = [invalid, iron](const ComponentPatch&) -> std::optional<std::vector<ItemStack>> {
                std::vector<ItemStack> items(invalid ? 28 : 27);
                items.at(7) = iron;
                items.back() = iron;
                return items;
            };
            data->with_container = [](const ComponentPatch& patch, std::span<const ItemStack>) { return std::optional{patch}; };
            rack.options.data = data;
            rack.open(start);
            const auto world = run(rack, blocks::air(), box);
            const auto* packed = block_entity_at(world, front, rack.level);
            if (invalid) {
                require(!packed && state_at(world, front, rack.level).is_air() && slot(world, 0, rack.level) == box,
                        "a nonempty 28th slot cannot be truncated");
                effects(rack, {});
            } else {
                require(packed && packed->slots.size() == 27 && packed->slots[7] == iron && packed->slots[26] == iron &&
                        packed->slots[0].empty() && packed->components == box.components &&
                        slot(world, 0, rack.level).empty(), "restore each slot, the name and the outlet debit");
                effects(rack, {1000, 2000}, DispenserAction::place_shulker);
                const auto next = rack.step();
                rack.open(world);
                require(rack.step() == next, "one placed box after restart");
            }
        }
    }
}

CIRCUIT_TEST("dispenser fire charge starts in the adjacent cell and debits only a successful launch") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const ItemStack charges{items::fire_charge, 2};
        Rack rack(game, surface);
        const auto world = run(rack, blocks::air(), charges);
        const auto birth = rack.strict->appearance(surface, {1});
        require(birth && birth->kind == EntityKind::small_fireball && birth->position == Vec3{7.5, 10.5, 6.5} &&
                birth->fireball().item == ItemStack{items::fire_charge, 1} &&
                birth->fireball().owner == circuit::entity::Uuid{} && !birth->fireball().launched &&
                birth->velocity.x > .88 && birth->velocity.x < 1.12 && std::abs(birth->velocity.y) < .12 &&
                std::abs(birth->velocity.z) < .12 && slot(world, 0).count == 1, "east one cell, unit speed with spread");
        effects(rack, {1018, 2000});
        const auto next = rack.step();
        rack.open(world);
        require(rack.step() == next, "same flight after checkpoint");
        Rack full(game, surface);
        const auto retained = run(full, blocks::air(), charges, false, true);
        require(slot(retained, 0) == charges, "linked id exhaustion");
        effects(full, {});
        Rack old(game, surface, player_rules);
        require(slot(run(old, blocks::air(), charges), 0) == charges, "older rules retain their original behavior");
        effects(old, {});
    }
}

CIRCUIT_TEST("dispenser action dropper always ejects special items and powder snow needs air") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Rack rack(game, surface);
        const auto start = rack.strict->dump();
        for (const auto item : {items::powder_snow_bucket, items::cod_bucket, items::firework_rocket,
                                items::by_name("minecraft:shulker_box").value()}) {
            rack.open(start);
            rack.step({place(pos, blocks::dispenser(facing, true)), insert(pos, 0, item, 1)});
            rack.step({place(pos.relative(Direction::west), blocks::redstone_block())});
            rack.step();
            rack.step();
            const auto world = rack.step();
            const auto drop = rack.strict->appearance(surface, {1});
            require(drop && drop->kind == EntityKind::item && drop->item().stack == ItemStack{item, 1} &&
                    state_at(world, front).is_air() && slot(world, 0).empty(), "a dropper cannot empty or place this item");
            effects(rack, {1000, 2000});
        }
        rack.open(start);
        const auto grass = state(rack, "short_grass");
        rack.step({place(front.relative(Direction::down), state(rack, "grass_block"))});
        const auto refused = run(rack, grass, {items::powder_snow_bucket, 1});
        const auto drop = rack.strict->appearance(surface, {1});
        require(drop && drop->item().stack == ItemStack{items::powder_snow_bucket, 1} &&
                state_at(refused, front) == grass, "even replaceable vegetation blocks the snow bucket");
        effects(rack, {1000, 2000, 1000, 2000});
    }
}

// The official stone equippable component. Swapping is disabled on
// purpose and does not prevent dispenser use.
ItemStack wearable_stack(int protocol, int target, bool dispensable = true, bool nobody = false) {
    std::vector<std::byte> bytes;
    for (int n : {target, 71, 0, 0, int(nobody)}) bytes.push_back(std::byte(n));
    if (nobody) bytes.push_back(std::byte{1});
    for (int n : {int(dispensable), 0, 1}) bytes.push_back(std::byte(n));
    if (protocol == 772)
        for (int n : {0, 0, 0x92, 0x0a}) bytes.push_back(std::byte(n));
    return {items::stone, 3, 0, ComponentPatch::make(protocol, {{28, std::move(bytes)}}, {}, {})};
}

CIRCUIT_TEST("dispenser equipment fills the selected hand or armor slot and retires each transient sample") {
    constexpr PlayerKey owner{4, 7};
    constexpr Vec3 at{7.5, 10, 6.5};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (int target = 0; target <= 5; ++target) {
            Rack rack(version, surface);
            const auto stack = wearable_stack(rack.bundle.protocol, target);
            auto one = stack;
            one.count = 1;
            auto left = stack;
            left.count = 2;
            rack.step({PlayerPresence{owner, at, false, true, 4}});
            const auto world = run(rack, blocks::air(), stack);
            constexpr std::array<int, 6> expected{40, 8, 7, 6, 5, 45};
            const auto equipped = expected.at(target);
            require(slot(world, 0) == left && rack.strict->player(owner)->slots[equipped] == one,
                    "one intact item, including the selected hotbar slot");
            effects(rack, {1000, 2000});
            const auto& events = rack.strict->events();
            const auto i = std::ranges::find(events, TraceKind::dispensed_equipment, &TraceRecord::kind);
            require(i != events.end() && i != events.begin() && i->pos == pos && i->c == unsigned(equipped) &&
                    i->a == owner.hi && i->b == owner.lo && std::ranges::count(events, i->kind, &TraceRecord::kind) == 1,
                    "one assignment in the same block tick");
            const auto key = i->key;
            for (auto* engine : {rack.strict.get(), rack.oracle.get()}) {
                const auto* sample = engine->dispensed_equipment(key);
                require(sample && *sample == DispensedEquipment{at, one} && dispensed_equipment_pair(*std::prev(i), *i, *sample),
                        "original component, position and debit survive projection");
            }
            rack.step();
            require(!rack.strict->dispensed_equipment(key) && !rack.oracle->dispensed_equipment(key), "one frame only");
        }
    }
}

CIRCUIT_TEST("dispenser equipment checks components, contact, special heads and the old fallback") {
    constexpr PlayerKey owner{4, 7};
    constexpr Vec3 at{7.5, 10, 6.5};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto protocol = std::string_view(version) == "java-1.21.4" ? 769 : 772;
        const auto removed = ComponentPatch::make(protocol, {}, {28}, {});
        for (int i = 0; i < 8; ++i) {
            Rack rack(version, surface);
            auto item = wearable_stack(protocol, 4, i != 0, i == 1);
            if (i == 2) item = {items::iron_helmet, 1, 0, removed};
            if (i == 3) item = {items::carved_pumpkin, 1, 0, removed};
            if (i == 4) item = {items::wither_skeleton_skull, 1};
            if (i == 5) item = {items::zombie_head, 1};
            auto where = at;
            if (i >= 6) where.x = i == 6 ? 6.69999998 : 6.7;
            rack.step({PlayerPresence{owner, where, i == 4 || i == 5}});
            const auto result = run(rack, blocks::air(), item);
            const bool keep = i == 3 || i == 4;
            effects(rack, {keep ? 1001 : 1000, 2000});
            const bool equipped = i == 7;
            const auto drop = rack.strict->appearance(surface, {1});
            auto one = item;
            one.count = 1;
            require(slot(result, 0).count == item.count - !keep &&
                    rack.strict->player(owner)->slots[5] == (equipped ? one : ItemStack{}) &&
                    (drop ? !keep && !equipped && drop->item().stack == one : keep || equipped),
                    "empty outlet, precise player width, spectator and removal behavior");
        }
        Rack legacy(version, surface, player_rules);
        legacy.step({PlayerPresence{owner, at}});
        const auto before = run(legacy, blocks::air(), {items::shield, 1});
        require(slot(before, 0).empty() && legacy.strict->appearance(surface, {1}) &&
                legacy.strict->player(owner)->slots[offhand_slot].empty(), "old shield ejection");
    }
}

CIRCUIT_TEST("dispenser equipment skips occupied or crouching players and keeps the pulse order") {
    constexpr PlayerKey first{4, 7}, second{5, 7};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Rack rack(game, surface);
        constexpr Vec3 at{7.5, 8.5, 6.5};
        auto base = rack.step({PlayerPresence{first, at}, PlayerPresence{second, at},
                               place(pos, blocks::dispenser(facing)), insert(pos, 0, items::shield, 1)});
        rack.open(base);
        rack.step({place(pos.relative(Direction::west), blocks::redstone_block())});
        rack.step();
        rack.step();
        const auto post = rack.step({PlayerSneak{first}});
        require(slot(post, 0).empty() && rack.strict->player(first)->slots[offhand_slot].empty() &&
                rack.strict->player(second)->slots[offhand_slot].item == items::shield, "standing only");
        rack.step({place(pos.relative(Direction::west), blocks::air()), insert(pos, 0, items::shield, 1)});
        rack.step({place(pos.relative(Direction::west), blocks::redstone_block())});
        rack.step();
        rack.step();
        rack.step();
        require(rack.strict->player(first)->slots[offhand_slot].item == items::shield, "free off hand");
    }
}

CIRCUIT_TEST("dispenser equipment follows section arrival across moves, reconnects and a restored maximal rank") {
    constexpr PlayerKey early{9, 7}, late{3, 7};
    constexpr Vec3 at{7.5, 10, 6.5};
    enum class Visit { stationary, local, crossing, relog, transfer, legacy, rollover };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto visit : {Visit::stationary, Visit::local, Visit::crossing, Visit::relog,
                           Visit::transfer, Visit::legacy, Visit::rollover}) {
            Rack rack(version, surface);
            auto start = rack.step({PlayerPresence{early, at}, PlayerPresence{late, at}});
            auto& players = start.level(surface).presences;
            require(players.size() == 2 && players[0].player == late && players[0].arrival == 1 &&
                    players[1].player == early && players[1].arrival == 0, "join order differs from player key order");
            if (visit == Visit::legacy) players[0].arrival = 0;
            if (visit == Visit::rollover) players[0].arrival = UINT64_MAX;
            rack.open(start);
            if (visit == Visit::local || visit == Visit::crossing) {
                const double x = visit == Visit::local ? 14.5 : 17.5;
                rack.step({PlayerMove{early, {x, 10, 6.5}}, PlayerMove{early, at}});
            }
            if (visit == Visit::relog || visit == Visit::rollover)
                rack.step({PlayerPresence{early, at, false, false}, PlayerPresence{early, at}});
            if (visit == Visit::transfer) {
                rack.level = DimensionId::the_nether;
                rack.step({PlayerPresence{early, at}});
                rack.level = surface;
                rack.step({PlayerPresence{early, at}});
            }
            const bool first = visit == Visit::stationary || visit == Visit::local;
            const auto world = run(rack, blocks::air(), {items::iron_helmet, 1});
            require(slot(world, 0).empty() &&
                    rack.strict->player(first ? early : late)->slots[5].item == items::iron_helmet &&
                    rack.strict->player(first ? late : early)->slots[5].empty(), "first eligible player after restart");
            if (visit == Visit::rollover) {
                const auto& compact = world.level(surface).presences;
                require(compact[0].arrival == 0 && compact[1].arrival == 1, "compact before the next arrival");
            }
        }
    }
}

CIRCUIT_TEST("dispenser equipment keeps body and saddle out of personal and workstation slots") {
    constexpr PlayerKey owner{4, 7};
    constexpr Vec3 at{7.5, 10, 6.5};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (int target = 6; target <= 7; ++target) {
            Rack rack(version, surface);
            if (rack.bundle.protocol == 769 && target == 7) continue;
            const auto item = wearable_stack(rack.bundle.protocol, target);
            auto one = item;
            one.count = 1;
            rack.step({PlayerPresence{owner, at}});
            const auto world = run(rack, blocks::air(), item);
            const auto player = *rack.strict->player(owner);
            require(std::ranges::all_of(player.slots, &ItemStack::empty) &&
                    std::ranges::all_of(player.table, &ItemStack::empty), "no menu alias");
            const auto& events = rack.strict->events();
            const auto receipt = std::ranges::find(events, TraceKind::dispensed_equipment, &TraceRecord::kind);
            if (rack.bundle.protocol == 769) {
                require(!player.has_extra_equipment() && receipt == events.end() &&
                        world.level(surface).entities.size() == 1, "older unsupported body is ejected");
                continue;
            }
            const auto index = target - 6;
            require(player.extra_equipment[index] == one && player.extra_equipment[1 - index].empty() &&
                    receipt != events.end() && receipt->c == std::uint64_t(extra_equipment_first + index) &&
                    world.level(surface).entities.empty(), "dedicated equipment receipt");
            rack.open(world);
            require(rack.strict->player(owner)->extra_equipment == player.extra_equipment, "preserved on reopen");
        }
    }
}

CIRCUIT_TEST("a dispenser attaches a chest of the animal's width only to a tame adult") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool tame : {false, true})
    for (auto species : {GroundSpecies::mule, GroundSpecies::trader_llama}) {
        Rack rack(version, surface);
        SpawnGroundMob mount{.species = species, .position = {7.5, 10., 6.5}, .health = 53.f, .no_ai = true};
        auto& p = mount.equipment.emplace(EquipmentProfile::initial(species));
        auto& h = std::get<MountData>(p.data);
        h.tame = tame;
        if (species == GroundSpecies::trader_llama) h.strength = 2;
        const auto before = rack.step({mount});
        const auto world = run(rack, blocks::air(), {items::chest, 1});
        const auto& live = world.overworld().entities.front();
        require(live.id == before.overworld().entities.front().id && slot(world, 0).empty(), "one chest");
        require(live.mob().equipped().profile.inventory.size() == (tame ? 3 * h.columns() : 0) &&
                world.overworld().entities.size() == (tame ? 1U : 2U), "one attachment or ejected item");
    }
}

CIRCUIT_TEST("dispensed saddles and harnesses occupy separate mount slots across a restart") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool flying : {false, true}) {
        Rack rack(version, surface);
        if (flying && rack.bundle.protocol == 769) continue;
        SpawnGroundMob mount{.species = flying ? GroundSpecies::happy_ghast : GroundSpecies::horse,
                             .position = {flying ? 9.25 : 7.5, 10., 6.5}, .health = flying ? 20.f : 53.f,
                             .no_ai = true, .no_gravity = true};
        auto& profile = mount.equipment.emplace(EquipmentProfile::initial(mount.species));
        if (!flying) std::get<MountData>(profile.data).tame = true;
        const auto before = rack.step({mount});
        const ItemStack piece{flying ? items::blue_harness : items::saddle, 1};
        const auto world = run(rack, blocks::air(), piece);
        require(world.overworld().entities.size() == 1 && slot(world, 0).empty(), "one debit without ejection");
        rack.open(world);
        const auto after = rack.step();
        const auto& body = after.overworld().entities.front();
        const auto& worn = body.mob().equipped().profile;
        require(body.id == before.overworld().entities.front().id &&
                worn.at(flying ? GearSlot::body : GearSlot::saddle) == piece &&
                worn.at(flying ? GearSlot::saddle : GearSlot::body).empty(), "only the matching slot changed");
    }
}

CIRCUIT_TEST("dispenser saddles a grown strider once in the versioned equipment slot") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool baby : {false, true}) {
        Rack rack(version, surface);
        SpawnGroundMob mount{.species = GroundSpecies::strider, .position = {7.5, 10., 6.5},
                             .health = 20.f, .no_ai = true};
        mount.equipment.emplace(EquipmentProfile::initial(mount.species)).age = baby ? -40 : 0;
        const auto before = rack.step({mount});
        const auto world = run(rack, blocks::air(), {items::saddle, 1});
        const auto& live = world.overworld().entities.front();
        require(live.kind == EntityKind::strider && live.id == before.overworld().entities.front().id &&
                slot(world, 0).empty(), "one strider dispense");
        const auto& p = live.mob().equipped().profile;
        require(p.at(GearSlot::saddle).empty() == baby && p.drop[7] == (!baby && rack.bundle.protocol == 772 ? 2.f : 0.f),
                "saddle slot and drop chance");
        require(world.overworld().entities.size() == (baby ? 2U : 1U), "only a rejected saddle is ejected");
        rack.open(world);
        require(rack.step().overworld().entities.front().mob().equipped().profile.at(GearSlot::saddle) ==
                p.at(GearSlot::saddle), "strider slot survives restart");
    }
}

CIRCUIT_TEST("a loaded dispenser saddles an adult pig without substituting a player slot") {
    constexpr Vec3 at{7.5, 10, 6.5};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool baby : {false, true}) {
        Rack rack(version, surface);
        const auto before = rack.step({SpawnAnimal{.species = AnimalSpecies::pig, .position = at, .age = baby ? -50 : 0}});
        const auto id = before.overworld().entities.front().id;
        const auto world = run(rack, blocks::air(), {items::saddle, 1});
        const auto& live = world.overworld().entities.front();
        require(live.kind == EntityKind::pig && live.id == id && slot(world, 0).empty(), "one dispenser debit");
        const auto& pig = live.animal().pig.read();
        require(pig.saddle.empty() == baby && pig.drop == (!baby && rack.bundle.protocol == 772 ? 2.f : 0.f),
                "young pigs cannot be saddled");
        require(world.overworld().entities.size() == (baby ? 2u : 1u), "only a rejected saddle is ejected");
        rack.open(world);
        require(rack.step().overworld().entities.front().animal().pig.read().saddle == pig.saddle,
                "reload preserves the equipment");
    }
}

CIRCUIT_TEST("dispenser equipment preserves the item, mob identity and guaranteed drop in each undead family") {
    constexpr Vec3 at{7.5, 10, 6.5};
    constexpr std::array<unsigned, 6> indices{0, 2, 3, 4, 5, 1};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (int target = 0; target != 6; ++target) {
            Rack rack(version, surface);
            SpawnZombie z{.position=at, .no_ai=true, .no_gravity=true, .can_pick_up_loot=true,
                          .drowned=target == 1, .zombified_piglin=target == 2};
            SpawnSkeleton sk{.position=at, .no_ai=true, .no_gravity=true, .can_pick_up_loot=true};
            if (target >= 3) {
                sk.species = static_cast<SkeletonSpecies>(target - 2);
                sk.health = skeleton_max_health(sk.species);
            }
            const auto seed = rack.step({SetDifficulty{2}, SetDayTime{18000}, target < 3 ? CommandBody{z} : CommandBody{sk}});
            require(seed.overworld().entities.size() == 1, "one wearer");
            const auto id = seed.overworld().entities.front().id;
            const auto stack = wearable_stack(rack.bundle.protocol, target);
            auto one = stack;
            one.count = 1;
            const auto out = run(rack, blocks::air(), stack);
            const auto& e = out.overworld().entities.at(0);
            const auto& profile = e.undead().loadout.get();
            const auto index = indices.at(target);
            require(e.id == id && e.undead().persistent && profile.equipment[index] == one &&
                    profile.drop_chances[index] == 2.f && slot(out, 0).count == 2, "one guaranteed mob drop");
            effects(rack, {1000, 2000});
            const auto& events = rack.strict->events();
            const auto cue = std::ranges::find(events, TraceKind::dispensed_equipment, &TraceRecord::kind);
            require(cue != events.end() && cue->a == id.value && !cue->b &&
                    cue->c == (mob_equipment_flag | index), "typed mob equipment cue");
            const auto key = cue->key;
            const auto* before = rack.strict->dispensed_equipment(key);
            const auto* reference = rack.oracle->dispensed_equipment(key);
            require(before && reference && *before == *reference && *before == DispensedEquipment{at, one} &&
                    dispensed_mob_equipment(*cue, *before), "matching equipment sidecars");
            auto invalid = *cue;
            invalid.b = 1;
            require(!dispensed_mob_equipment(invalid, *before), "reserved mob identity");
            invalid = *cue;
            invalid.c |= 1ULL << 54;
            require(!dispensed_mob_equipment(invalid, *before), "unexpected high bits");
            rack.step();
            require(!rack.strict->dispensed_equipment(key), "retired event");
            rack.open(out);
            require(rack.step().overworld().entities.at(0).undead().loadout.get().equipment[index] == one,
                    "equipment survives restore");
        }
    }
}

CIRCUIT_TEST("dispenser equipment orders players and mobs together across sections and cold loads") {
    constexpr Vec3 at{7.5, 10, 6.5};
    constexpr PlayerKey player{7, 90};
    enum class Scenario { first, last, left, relog, full, occupied, no_pickup };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto scenario : {Scenario::first, Scenario::last, Scenario::left, Scenario::relog,
                              Scenario::full, Scenario::occupied, Scenario::no_pickup}) {
            Rack rack(version, surface);
            const bool first = scenario == Scenario::first || scenario == Scenario::occupied || scenario == Scenario::no_pickup;
            SpawnZombie z{.position=at, .no_ai=true, .no_gravity=true, .can_pick_up_loot=scenario != Scenario::no_pickup};
            if (scenario == Scenario::occupied) {
                z.slots = 1 << 5;
                z.equipment.push_back({items::leather_helmet, 1});
            }
            auto seed = rack.step({SetDifficulty{2}, SetDayTime{18000}, first ? CommandBody{z} : CommandBody{PlayerPresence{player, at}},
                                   first ? CommandBody{PlayerPresence{player, at}} : CommandBody{z}});
            auto& actor = seed.level(surface).entities.at(0).undead();
            if (scenario == Scenario::full) actor.set_arrival(UINT64_MAX);
            rack.open(seed);
            if (scenario == Scenario::left)
                rack.step({PlayerMove{player, {17.5, 10, 6.5}}, PlayerMove{player, at}});
            if (scenario == Scenario::relog || scenario == Scenario::full)
                rack.step({PlayerPresence{player, at, false, false}, PlayerPresence{player, at}});
            const bool mob = scenario == Scenario::first || scenario == Scenario::left ||
                             scenario == Scenario::relog || scenario == Scenario::full;
            const auto out = run(rack, blocks::air(), {items::iron_helmet, 1});
            const auto& worn = out.overworld().entities.at(0).undead();
            require(slot(out, 0).empty() && (worn.loadout.get().equipment[5].item == items::iron_helmet) == mob &&
                    (rack.strict->player(player)->slots[5].item == items::iron_helmet) != mob,
                    "arrival among eligible wearers");
            if (scenario == Scenario::full)
                require(!worn.arrival() && out.overworld().presences.at(0).arrival == 1,
                        "overflow compacts mob and player together");
            if (scenario == Scenario::occupied)
                require(worn.loadout.get().equipment[5].item == items::leather_helmet, "no replacement");
        }
    }
}
} // namespace
} // namespace circuit::test::dispenser
