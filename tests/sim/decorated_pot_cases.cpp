// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include <circuit/gameplay/decorated_pot.hpp>
#include <circuit/gameplay/reward_loot.hpp>

namespace {
using namespace circuit::test;
constexpr BlockPos pot{8, 64, 8};
constexpr PlayerKey user{13, 38};
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};

struct Pots : dispenser::Rack {
    explicit Pots(const char* version) : Rack(version, DimensionId::overworld) {
        auto data = std::make_shared<GameData>();
        data->pot_breakers = {items::iron_sword};
        data->keeps_pot = {44};
        data->enchantment_level = [](const ItemStack& stack, std::uint32_t id) -> long {
            return id == 44 && !stack.components.empty();
        };
        options.data = std::move(data);
        open(strict->dump());
        const auto block = registry::find_block(bundle.schema.content_release, "decorated_pot").value();
        step({place(pot, BlockState::registered(registry::block(block).default_state)),
              place({6, 63, 8}, blocks::stone()), PlayerPresence{user, {6.5, 64, 8.5}}, PlayerMode{user, 0}});
    }
    PlayerUse use(std::uint8_t slot = hotbar_first) const {
        return {user, slot, pot, Direction::north, Direction::east, Direction::east, false, true, 3, 3};
    }
    BlockEntity at(BlockPos p = pot) const { return strict->block_entity(level, p).value().value(); }
    std::vector<ItemStack> drops() const {
        std::vector<ItemStack> stacks;
        for (auto& e : of_kind(strict->events(), TraceKind::entity_spawned))
            if (const auto birth = strict->appearance(level, {e.a}); birth && birth->kind == EntityKind::item)
                stacks.push_back(birth->item().stack);
        return stacks;
    }
};

CIRCUIT_TEST("a brush keeps the first face, enforces ten turns and releases exactly one treasure") {
    for (auto version : versions) for (bool sand : {false, true}) {
        Pots m(version);
        const auto material = [&](const char* name) {
            const auto type = registry::find_block(m.bundle.schema.content_release, name).value();
            return BlockState::registered(registry::block(type).default_state);
        };
        const auto state = material(sand ? "suspicious_sand" : "suspicious_gravel");
        SetBlock set{pot, state.raw(), {}, true};
        set.treasure = Brushable{Excavation{{items::diamond, 4}}};
        m.step({place(pot.relative(Direction::down), blocks::stone()), set,
                SetPlayerSlot{user, hotbar_first, {items::brush, 1}}});
        auto stroke = m.use();
        const auto clicks = [&] {
            const auto facts = m.strict->criteria();
            require(std::ranges::equal(facts, m.oracle->criteria()), "same brush criteria");
            return std::ranges::count_if(facts, [](const auto& fact) {
                return fact.trigger == "minecraft:item_used_on_block" && fact.stack.item == items::brush;
            });
        };
        m.step({stroke});
        require(clicks() == 1 && !m.at().treasure->strokes &&
                m.strict->player(user)->statistics.get(StatisticKind::used, "minecraft:brush") == 1,
                "the click counts before a stroke exposes the treasure");
        stroke.brush_only = true;
        for (int i = 1; i <= 10; ++i) {
            stroke.face = i == 1 ? Direction::north : Direction::south;
            m.step({stroke});
            require(!clicks() && m.strict->player(user)->statistics.get(StatisticKind::used, "minecraft:brush") == 1,
                    "a stroke is not another click");
            require(of_kind(m.strict->events(), TraceKind::brush_stroke).size() == 1, "accepted stroke");
            if (i == 10) break;
            const auto record = m.at().treasure;
            require(record && record->strokes == i && record->face == Direction::north &&
                    record->dust() == (i < 3 ? 1 : i < 6 ? 2 : 3), "stages and first face");
            if (i == 6) m.open(m.strict->dump());
            for (int j = 1; j < 9; ++j) m.step();
            m.step({stroke});
            require(m.at().treasure->strokes == i && !m.strict->player(user)->slots[hotbar_first].damage,
                    "early stroke cannot advance or wear");
        }
        require(m.strict->block(m.level, pot) == material(sand ? "sand" : "gravel") &&
                !m.strict->block_entity(m.level, pot).value() && m.strict->player(user)->slots[hotbar_first].damage == 1,
                "ordinary block, no tile and one durability");
        require(m.drops() == std::vector<ItemStack>{{items::diamond, 4}}, "exact stack");
        const auto birth = of_kind(m.strict->events(), TraceKind::entity_spawned).front();
        const auto drop = m.strict->appearance(m.level, {birth.a});
        require(drop && drop->position == Vec3{8.5, 64.625, 7.5} && drop->velocity == Vec3{} &&
                !drop->item().pickup_delay, "stationary, immediately available on the initial side");
    }
}

CIRCUIT_TEST("interrupted brushing decays by two and an unsupported brushable block shatters") {
    for (auto version : versions) {
        Pots m(version);
        const auto type = registry::find_block(m.bundle.schema.content_release, "suspicious_gravel").value();
        const auto gravel = BlockState::registered(registry::block(type).default_state);
        SetBlock set{pot, gravel.raw(), {}, true};
        set.treasure = Brushable{Excavation{{items::diamond, 1}}};
        const auto floor = pot.relative(Direction::down);
        m.step({place(floor.relative(Direction::down), blocks::stone()), place(floor, blocks::stone()),
                set, SetPlayerSlot{user, offhand_slot, {items::brush, 1}}});
        m.step();
        m.step();
        auto stroke = m.use(offhand_slot);
        stroke.brush_only = true;
        for (int i = 0; i < 4; ++i) {
            if (i) for (int t = 0; t < 9; ++t) m.step();
            m.step({stroke});
        }
        // The last stroke is a command: its forty ticks count from the preceding clock.
        for (int t = 0; t < 38; ++t) m.step();
        require(m.at().treasure->strokes == 4, "grace period");
        m.step();
        require(m.at().treasure->strokes == 2, "first decay");
        for (int t = 0; t < 4; ++t) m.step();
        require(m.at().treasure == set.treasure && m.strict->block(m.level, pot) == gravel, "retained treasure");
        // The two turns count from the clock that the command reads.
        m.step({place(floor, blocks::air())});
        m.step();
        const auto events = of_kind(m.strict->events(), TraceKind::entity_spawned);
        require(events.size() == 1, "gravity after two turns");
        const auto actor = m.strict->appearance(m.level, {events.front().a});
        require(actor && actor->kind == EntityKind::falling_block && actor->falling().cancel_drop, "fragile carrier");
        m.open(m.strict->dump());
        int broken{};
        for (int t = 0; t < 16; ++t) {
            m.step();
            require(m.drops().empty(), "no block item or treasure");
            if (!of_kind(m.strict->events(), TraceKind::brush_shatter).empty()) ++broken;
        }
        require(broken == 1 && m.strict->block(m.level, floor) == blocks::air(), "one shatter, no landing");
    }
}

struct PotLoot final : RewardTable {
    std::uint8_t diamonds{2};
    const std::string& sequence() const noexcept override { static const std::string name{"lab:pot"}; return name; }
    SequenceIdHash sequence_hash() const noexcept override { return {}; }
    std::optional<std::vector<ItemStack>> roll(const GameData&, RewardRandom&, const RewardContext& env) const override {
        if (env.position == pot) return std::vector<ItemStack>{{items::diamond, diamonds}};
        return std::vector<ItemStack>{{items::apple, 1}};
    }
};

CIRCUIT_TEST("a sealed pot checks insertion against the loot at its location") {
    for (auto version : versions) for (auto held : {items::apple, items::diamond}) {
        Pots m(version);
        auto data = std::make_shared<GameData>();
        data->reward_tables["lab:pot"] = std::make_shared<PotLoot>();
        m.options.data = data;
        auto state = m.strict->dump();
        auto& box = state.level(m.level).block_entities.at(0).second;
        box.loot = {DeferredLoot::Table::named, 5, "lab:pot"};
        m.open(state);
        m.step({SetPlayerSlot{user, hotbar_first, {held, 1}}, m.use()});
        const auto after = m.at();
        const auto hand = m.strict->player(user)->slots[hotbar_first];
        require(!after.loot && after.slots[0] == ItemStack{items::diamond, static_cast<std::uint8_t>(held == items::apple ? 2 : 3)},
                "only matching loot grows");
        require(hand == (held == items::apple ? ItemStack{items::apple, 1} : ItemStack{}), "only matching items are spent");
    }
}

CIRCUIT_TEST("breaking a sealed pot reserves enough drops for the loot at its location") {
    for (auto version : versions) for (unsigned room : {1u, 2u}) {
        Pots m(version);
        auto data = std::make_shared<GameData>();
        auto table = std::make_shared<PotLoot>();
        table->diamonds = 11; // A spill can split off as few as ten items.
        data->reward_tables["lab:pot"] = table;
        m.options.data = data;
        auto state = m.strict->dump();
        state.next_entity_id = UINT64_MAX - room;
        state.level(m.level).block_entities.at(0).second.loot = {DeferredLoot::Table::named, 5, "lab:pot"};
        m.open(state);
        m.step({PlayerMode{user, 1}, PlayerBreak{user, pot, false}});
        const auto rejected = of_kind(m.strict->events(), TraceKind::command_rejected);
        if (room == 1) {
            require(rejected.size() == 1 && rejected.front().b == std::to_underlying(ErrorCode::counter_overflow) &&
                    m.at() == state.level(m.level).block_entities.at(0).second && m.drops().empty(), "pot still sealed");
        } else {
            require(rejected.empty() && m.strict->block(m.level, pot) == blocks::air(), "enough room to break the pot");
            unsigned total{};
            for (const auto& stack : m.drops()) {
                require(stack.item == items::diamond, "only the treasure spills");
                total += stack.count;
            }
            require(total == 11, "all diamonds accounted for");
        }
    }
}

CIRCUIT_TEST("decorated pot clicks keep separate quantities and coalesce only identical wobbles") {
    for (auto version : versions) {
        Pots m(version);
        const auto named_egg = named(items::egg, 2, "test", 0, m.bundle.protocol);
        m.step({SetPlayerSlot{user, hotbar_first, named_egg}, m.use(), m.use(), m.use(),
                SetPlayerSlot{user, hotbar_first, {items::egg, 1}}, m.use()});
        const auto uses = of_kind(m.strict->events(), TraceKind::decorated_pot_use);
        const auto moves = of_kind(m.strict->events(), TraceKind::decorated_pot_wobble);
        require(uses.size() == 4 && uses[0].a == 1 && uses[0].b == 1 && uses[0].c == 16 &&
                uses[1].a == 1 && uses[1].b == 2 && uses[1].c == 16 && uses[2].a == 2 && uses[3].a == 2,
                "one cue per action, including empty hands and a mismatched name");
        require(moves.size() == 2 && moves[0].a == 0 && moves[1].a == 1, "one positive and one negative motion");
        require(m.at().slots[0] == named_egg && m.strict->player(user)->slots[hotbar_first].count == 1,
                "a failed click keeps its item");
        m.open(m.strict->dump());
        m.step({SetPlayerSlot{user, offhand_slot, named_egg}, m.use(offhand_slot)});
        auto three = named_egg;
        three.count = 3;
        require(m.at().slots[0] == three && m.strict->player(user)->slots[offhand_slot].count == 1,
                "the resumed slot accepts the same patch from the other hand");
        auto creative = m.use(offhand_slot);
        creative.survival = false;
        m.step({PlayerMode{user, 1}, creative});
        require(m.at().slots[0].count == 4 && m.strict->player(user)->slots[offhand_slot].count == 1,
                "creative insertion only increments the pot");
    }
}

CIRCUIT_TEST("decorated pots reject a full slot, wrong hand and stale restricted targets without placing") {
    for (auto version : versions) {
        Pots m(version);
        auto off = m.use(offhand_slot);
        off.decorated_pot_only = true;
        m.step({insert(pot, 0, items::stone, 64), SetPlayerSlot{user, offhand_slot, {items::stone, 2}}, off});
        require(m.at().slots[0].count == 64 && m.strict->player(user)->slots[offhand_slot].count == 2 &&
                of_kind(m.strict->events(), TraceKind::decorated_pot_use).empty(), "silent offhand refusal");
        auto click = m.use();
        click.decorated_pot_only = true;
        m.step({SetPlayerSlot{user, hotbar_first, {items::stone, 1}}, click});
        const auto denied = of_kind(m.strict->events(), TraceKind::decorated_pot_use);
        require(denied.size() == 1 && denied[0].a == 2 && !denied[0].b && !denied[0].c, "full pot refuses");
        m.step({place(pot, blocks::stone()), click});
        require(of_kind(m.strict->events(), TraceKind::command_rejected).size() == 1 &&
                of_kind(m.strict->events(), TraceKind::decorated_pot_use).empty() &&
                m.strict->block(m.level, pot.relative(Direction::north)) == blocks::air() &&
                m.strict->player(user)->slots[hotbar_first].count == 1, "restricted click cannot become placement");
    }
}

CIRCUIT_TEST("decorated pot automation handles partial stacks and measures fullness through stone") {
    constexpr auto output = pot.relative(Direction::east, 2);
    constexpr auto above = pot.relative(Direction::up);
    constexpr auto below = pot.relative(Direction::down);
    for (auto version : versions) {
        Pots m(version);
        m.step({place(pot.relative(Direction::east), blocks::stone()),
                place(output.relative(Direction::down), blocks::stone()),
                place(output, blocks::comparator(Direction::east)), insert(pot, 0, items::stone, 32)});
        for (int i = 0; i < 4; ++i) m.step();
        require(m.at(output).signal == 8, "one half-full slot");
        m.step({place(above, blocks::hopper()), insert(above, 0, items::egg, 2), insert(above, 1, items::stone, 2)});
        require(m.at().slots[0].count == 33 && m.at(above).slots[0].count == 2 &&
                m.at(above).slots[1].count == 1, "feed a matching item");
        m.step({place(below, blocks::hopper())});
        require(m.at().slots[0].count == 32 && m.at(below).slots[0] == ItemStack{items::stone, 1},
                "extract one item from the bottom");
        require(of_kind(m.strict->events(), TraceKind::decorated_pot_use).empty() &&
                of_kind(m.strict->events(), TraceKind::decorated_pot_wobble).empty(), "automation is silent");
        for (auto id : {items::stone, items::egg}) {
            Pots n(version);
            n.step({insert(pot, 0, items::stone, 1), place(above, blocks::dispenser(Direction::down, true)),
                    insert(above, 0, id, 1)});
            n.step({place(above.relative(Direction::up), blocks::redstone_block())});
            for (int i = 0; i < 3; ++i) n.step();
            require(n.at().slots[0].count == (id == items::stone ? 2 : 1) &&
                    n.at(above).slots[0].empty() == (id == items::stone) && n.drops().empty(),
                    "the dropper retains an incompatible stack");
        }
    }
}

CIRCUIT_TEST("decorated pot survival break releases the slot before any ceramic drops") {
    for (auto version : versions) for (int mode = 0; mode < 4; ++mode) {
        Pots m(version);
        const auto tool = mode == 1 ? ItemStack{items::iron_sword, 1} :
                          mode == 2 ? named(items::iron_sword, 1, "keep", 0, m.bundle.protocol) : ItemStack{};
        m.step({insert(pot, 0, items::apple, 3), SetPlayerSlot{user, hotbar_first, tool},
                PlayerMode{user, static_cast<std::uint8_t>(mode == 3)}, PlayerBreak{user, pot, mode != 3}});
        const auto items_out = m.drops();
        require(m.strict->block(m.level, pot) == blocks::air() && !items_out.empty() &&
                items_out.front() == ItemStack{items::apple, 3}, "the contents spill first");
        if (mode == 1) require(items_out.size() == 5 && std::ranges::all_of(items_out.begin() + 1, items_out.end(),
                [](const auto& s) { return s == ItemStack{items::brick, 1}; }), "four separate bricks");
        else if (mode == 3) require(items_out.size() == 1, "creative gives no extra item");
        else require(items_out.size() == 2 && items_out.back() == ItemStack{items::decorated_pot, 1},
                     "intact pot by hand or with a preserving enchantment");
    }
    for (auto version : versions) {
        Pots m(version);
        m.step({PlayerMode{user, 1}, PlayerBreak{user, pot, false}});
        require(m.strict->block(m.level, pot) == blocks::air() && m.drops().empty(),
                "creative can break an empty pot without reserving an entity id");
    }
}

CIRCUIT_TEST("decorated pots shatter for snowballs and eggs but keep experience bottles and pearls out") {
    for (auto version : versions) for (auto item : {items::snowball, items::egg, items::experience_bottle, items::ender_pearl}) {
        Pots m(version);
        const auto name = item == items::snowball ? "snowball" : item == items::egg ? "egg" :
                          item == items::experience_bottle ? "experience_bottle" : "ender_pearl";
        SummonEntity shot{std::string("minecraft:") + name, {8.5, 64.5, 10.0}, {0., 0., -2.}};
        shot.projectile.emplace().item = {item, 1};
        m.step({insert(pot, 0, items::apple, 2), shot});
        require(of_kind(m.strict->events(), TraceKind::command_rejected).empty(), "valid shot");
        const bool shatter = item == items::snowball || item == items::egg;
        auto out = m.drops();
        if (is_decorated_pot(m.strict->block(m.level, pot).value())) {
            m.step();
            out = m.drops();
        }
        require(is_decorated_pot(m.strict->block(m.level, pot).value()) != shatter, "impact selects the projectile class");
        if (shatter) {
            const auto events = of_kind(m.strict->events(), TraceKind::level_event);
            require(std::ranges::any_of(events, [](const auto& e) { return e.pos == pot && e.a == 2001; }) &&
                    out.size() == 5 && out.back() == ItemStack{items::apple, 2}, "projectile spills the contents last");
        } else require(m.at().slots[0] == ItemStack{items::apple, 2}, "the slot stays intact");
    }
}

// Both official servers, one shot from above for each pair.
CIRCUIT_TEST("projectiles break pots, chorus flowers and dripstone only while their rule allows it") {
    struct Pair { const char* block; const char* shot; bool breaks; };
    for (auto version : versions) for (const bool allowed : {true, false})
        for (const auto& pair : {Pair{"decorated_pot", "arrow", true}, Pair{"decorated_pot", "trident", true},
                                 Pair{"decorated_pot", "snowball", true}, Pair{"decorated_pot", "small_fireball", true},
                                 Pair{"decorated_pot", "wind_charge", true}, Pair{"chorus_flower", "arrow", true},
                                 Pair{"chorus_flower", "snowball", true}, Pair{"chorus_flower", "trident", true},
                                 Pair{"chorus_flower", "wind_charge", true}, Pair{"pointed_dripstone", "trident", true},
                                 Pair{"pointed_dripstone", "arrow", false}, Pair{"glass", "arrow", false}}) {
            Pots m(version);
            const auto type = registry::find_block(m.bundle.schema.content_release, pair.block).value();
            // A block with rules of its own is placed in that form.
            const auto usual = [](std::uint32_t block) {
                const auto state = registry::block(block).default_state;
                return circuit::gameplay::physics::modeled_state_of(state).value_or(BlockState::registered(state));
            };
            const auto target = usual(type);
            const std::string_view name = pair.block;
            const auto floor = registry::find_block(m.bundle.schema.content_release, name == "chorus_flower" ? "end_stone" : "stone").value();
            m.step({SetGameRule{"projectilesCanBreakBlocks", allowed},
                    place(pot.relative(Direction::down), usual(floor)),
                    place(pot, target)});
            require(m.strict->block(m.level, pot) == target, std::string("placed ") + pair.block);
            SummonEntity shot{std::string("minecraft:") + pair.shot, {8.5, 66.5, 8.5}, {0, -1, 0}};
            if (std::string_view(pair.shot) == "trident") {
                shot.projectile.emplace().item = {items::trident, 1};
                shot.projectile->flight.emplace();
            }
            if (std::string_view(pair.shot) == "small_fireball" || std::string_view(pair.shot) == "wind_charge") {
                shot.projectile.emplace().directional.emplace();
                if (std::string_view(pair.shot) == "small_fireball") shot.projectile->item = {items::fire_charge, 1};
            }
            m.step({shot});
            require(of_kind(m.strict->events(), TraceKind::command_rejected).empty(), std::string("a valid ") + pair.shot);
            for (int i = 0; i < 12; ++i) m.step();
            const auto left = m.strict->block(m.level, pot).value();
            const auto now = registry::block_of(circuit::gameplay::physics::registry_state_of(left).value());
            require((now && *now == type) != (allowed && pair.breaks), std::string(pair.shot) + " on " + pair.block + (allowed ? "" : " (forbidden)"));
        }
}

// Its packed state equals the registry number of a chorus flower.
CIRCUIT_TEST("a projectile leaves a note block alone whatever its note") {
    for (auto version : versions) for (int note = 0; note < 25; ++note) {
        Pots m(version);
        const auto target = blocks::note_block(static_cast<std::uint8_t>(registry::Instrument::bit), static_cast<std::uint8_t>(note));
        const auto below = registry::find_block(m.bundle.schema.content_release, "emerald_block").value();
        m.step({place(pot.relative(Direction::down), BlockState::registered(registry::block(below).default_state)), place(pot, target)});
        const SummonEntity arrow{"minecraft:arrow", {8.5, 66.5, 8.5}, {0, -1, 0}};
        m.step({arrow});
        for (int i = 0; i < 12; ++i) m.step();
        require(m.strict->block(m.level, pot) == target, "note " + std::to_string(note));
    }
}
} // namespace
