// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/survival.hpp>
#include <circuit/gameplay/rng.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>
#include <set>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
namespace storage = circuit::storage;

constexpr circuit::entity::Uuid ns{225, 301};
constexpr auto ow = DimensionId::overworld;
constexpr PlayerKey who{105, 200};

WorldDump start() {
    WorldDump state;
    state.next_entity_id = 1;
    state.entity_namespace = ns;
    return state;
}

// Use each history in a continuous oracle, a production engine and a
// diagnostic strict engine restored at a tick boundary. Replay the
// durable journal independently from its last checkpoint.
struct Actions {
    const VersionBundle& bundle;
    runtime::EngineOptions options;
    storage::Checkpoint saved;
    std::unique_ptr<runtime::Engine> oracle, server;
    Admissions admit;
    MemoryFilesystem disk;
    Path root{"/actions"};
    storage::WorldDirectory writer;
    std::vector<TickInput> journal;

    explicit Actions(const char* id, std::shared_ptr<const GameData> data = {})
        : bundle(**BundleRegistry::select_for_replay(id, player_rules)),
          saved{id, std::string(player_rules), 13, start(), {}},
          writer(disk, root, id, std::string(player_rules), ns) {
        options.data = std::move(data);
        options.overworld_floor_y = 0;
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 13, options, &saved.state);
        server = runtime::server_engine_factory()(bundle, 13, options, &saved.state);
        writer.checkpoint(saved).value();
        step({ticket(1, {}, 0)});
    }

    void step(std::vector<CommandBody> bodies = {}) {
        const TickInput input{oracle->time() + 1, admit(std::move(bodies))};
        writer.append(input, true).value();
        journal.push_back(input);
        const auto prior = storage::decode_checkpoint(storage::encode_checkpoint(saved), {.expected_entity_namespace = ns}).value();
        auto strict = runtime::strict_engine_factory()(bundle, 13, options, &prior.state);
        strict->advance(input.commands);
        oracle->advance(input.commands);
        server->advance(input.commands);
        saved.state = oracle->dump();
        require(strict->dump() == saved.state && server->dump() == saved.state, "same restored and continuous states");
        require(strict->trace() == oracle->trace() && strict->events() == oracle->events() &&
                strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                "ordered evidence and dirty columns");
        require(server->events() == strict->events() && server->trace().empty(), "production events");
    }

    void recover() {
        auto disk_copy = disk.crashed();
        storage::WorldDirectory dir(disk_copy, root, saved.bundle_id, std::string(player_rules), ns);
        const auto history = dir.recover().value().value();
        require(history.inputs == journal, "no input changed during journal recovery");
        auto replay = runtime::server_engine_factory()(bundle, 13, options, &history.checkpoint.state);
        for (const auto& input : history.inputs) replay->advance(input.commands);
        require(replay->dump() == saved.state, "journal reproduced all extensions");
        writer.checkpoint(saved).value();
        journal.clear();
    }
};

SetBlock command(BlockPos p, BlockState s) { return {p, s.raw(), std::nullopt, true}; }

CIRCUIT_TEST("operator observer pulses reproduce the six directions without changing direct sets") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions world(id);
        std::vector<BlockPos> cells;
        std::vector<CommandBody> lamps, set, same, powered, lower;
        int n = 0;
        for (auto d : all_directions) {
            const BlockPos p{3 + (n % 3) * 5, 5, 3 + (n / 3) * 5};
            ++n;
            cells.push_back(p);
            lamps.push_back(place(p.relative(opposite(d)), blocks::lamp()));
            set.emplace_back(command(p, blocks::observer(d)));
            same.emplace_back(command(p, blocks::observer(d)));
            powered.emplace_back(command(p, blocks::observer(d, true)));
            lower.emplace_back(command(p, blocks::observer(d)));
        }
        constexpr BlockPos direct{10, 4, 13}, fresh{3, 4, 13};
        set.push_back(place(direct, blocks::observer(Direction::east)));
        set.emplace_back(command(fresh, blocks::observer(Direction::south, true)));
        world.step(lamps);
        const auto verify = [&](int step, bool lowering = false) {
            const auto& state = world.saved.state;
            const auto& pending = state.overworld().ticks;
            for (std::size_t i = 0; i < cells.size(); ++i) {
                const auto p = cells[i];
                const auto lamp = p.relative(opposite(all_directions[i]));
                const bool pulse = step == 2 || step == 3;
                require(state_at(state, p) == blocks::observer(all_directions[i], pulse) &&
                        state_at(state, lamp) == blocks::lamp((lowering || step >= 2) && step < 8), "pulse and delayed lamp");
                const auto due = [&](BlockPos at, BlockType block, int wait) {
                    return std::ranges::count_if(pending, [&](const auto& entry) {
                        const auto& t = entry.tick;
                        return t.pos == at && t.block == block && t.priority == 0 && t.due == state.time + wait;
                    });
                };
                if (step < 4) require(due(p, BlockType::observer, step % 2 ? 1 : 2) == 1, "pending observer delay");
                if (step >= 4 && step < 8) require(due(lamp, BlockType::redstone_lamp, 8 - step) == 1, "lamp delay");
                if (lowering && step < 4) require(due(lamp, BlockType::redstone_lamp, 4 - step) == 1, "earlier lamp delay");
            }
            const auto queued = (step < 4 ? 1u : 0u) + ((lowering || step >= 4) && step < 8 ? 1u : 0u);
            require(pending.size() == cells.size() * queued, "no stray pulse or duplicate");
            require(state_at(state, direct) == blocks::observer(Direction::east) &&
                    state_at(state, fresh) == blocks::observer(Direction::south), "direct set and fresh powered control");
        };
        const auto pulse = [&](const std::vector<CommandBody>& inputs, bool lowering = false) {
            world.step(inputs);
            verify(1, lowering);
            world.recover();
            for (int tick = 2; tick <= 8; ++tick) {
                world.step();
                verify(tick, lowering);
            }
        };
        pulse(set);
        pulse(same);
        for (int i = 0; i < 2; ++i) {
            world.step(powered);
            require(world.saved.state.overworld().ticks.empty(), "no pulse when forcing existing observers on");
            for (const auto p : cells) require(state_at(world.saved.state, p).flag(), "held powered");
        }
        pulse(lower, true);
        world.recover();
    }
}

CIRCUIT_TEST("v14 animal inputs bind identity and seed at birth before timer or output changes") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions world(id);
        const auto& b = world.bundle;
        // No bad position may consume an id or generate a remote column.
        world.step({SpawnAnimal{AnimalSpecies::cow, {1, 1e12, 0}},
                    SpawnAnimal{AnimalSpecies::sheep, {2048, 1, 0}}});
        const auto refused = of_kind(world.oracle->trace(), TraceKind::command_rejected);
        require(refused.size() == 2 && refused[0].b == static_cast<unsigned>(ErrorCode::out_of_bounds) &&
                refused[1].b == static_cast<unsigned>(ErrorCode::unloaded_chunk) && world.saved.state.next_entity_id == 1,
                "bounds and loaded column precede allocation");
        const std::array births{
            SpawnAnimal{AnimalSpecies::chicken, {1.5, 1, 1.5}, 0, 2, 3},
            SpawnAnimal{AnimalSpecies::cow, {6.5, 1, 3.5}, -3, 5},
            SpawnAnimal{AnimalSpecies::sheep, {8.5, 1, 9.5}, 1, 2}};
        world.step({births[0], births[1], births[2]});
        require(world.saved.state.next_entity_id == 4 && world.saved.state.overworld().entities.size() == 3, "three births");
        std::set<circuit::entity::Uuid> uuids;
        for (std::size_t i = 0; i < births.size(); ++i) {
            const auto& e = world.saved.state.overworld().entities.at(i);
            const auto start_state = animal::initialize(births[i], EntityId{i + 1}, b.world).value();
            const auto first = animal::advance(start_state).value().after;
            require(e.id.value == i + 1 && e.uuid != circuit::entity::Uuid{} && uuids.insert(e.uuid).second &&
                    e.position == births[i].position && e.seeded && e.own_random == first.random_state &&
                    animal_species(e.kind) == first.species && e.animal().no_gravity && e.animal().timers == first.timers &&
                    e.tick_count == 1 && !entity_payload_fault(e), "first tick sees the exact birth stream and timer");
        }
        world.recover();
        world.step();
        world.step();
        const auto& animals = world.saved.state.overworld().entities;
        require(animals.size() == 4 && animals[3].kind == EntityKind::item && animals[3].item().stack.count == 1 &&
                animals[3].item().stack.item == items::by_name("minecraft:egg").value() &&
                animals[3].uuid != circuit::entity::Uuid{} && !uuids.contains(animals[3].uuid), "one independent egg");
        require(animals[1].animal().timers.age == 0 && animals[0].animal().timers.egg_lay_time.value() >= 6000,
                "maturity and renewal survive a checkpoint");
        world.recover();
    }
}

CIRCUIT_TEST("recorded wear resolves on the actual submitted stack for breaks and uses") {
    auto data = std::make_shared<GameData>();
    data->enchantments_of = [](const auto&, bool) {
        return std::vector<std::pair<std::uint32_t, int>>{{7, 0}, {8, 1}, {9, 1}};
    };
    data->enchantment_effects[7].item_damage.emplace_back().chance.a = 1;
    auto& mismatch = data->enchantment_effects[8].item_damage.emplace_back();
    mismatch.requirement.emplace().items = {"minecraft:iron_sword"};
    mismatch.chance.a = 1;
    data->enchantment_effects[9].item_damage.emplace_back().chance.a = 0.5f;
    auto derived = Rng::derive({7, who.hi, who.lo, 5});
    Rng restored(Rng::derive_seed({7, who.hi, who.lo, 5}));
    for (int n = 0; n < 16; ++n) require(derived.next() == restored.next(), "record the state before the first draw");

    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(id, data);
        const auto& b = w.bundle;
        w.step({PlayerPresence{who, {1.5, 1, 1.5}}, PlayerMode{who, 0}});
        const auto slot = [&] { return w.server->player(who)->slots[36]; };
        constexpr BlockPos at{3, 1, 1};
        const auto pick = items::by_name("minecraft:iron_pickaxe").value();
        const auto protected_pick = named(pick, 1, "protected", 0, b.protocol);
        const ItemStack plain{pick, 1};
        // Independent SplitMix64 vectors have first floats about 0.883
        // and 0.113 respectively, before the 0.5 chance comparison.
        require(!spares_durability(protected_pick, data.get(), 0) && spares_durability(protected_pick, data.get(), 3) &&
                !spares_durability(plain, data.get(), 3) && !spares_durability(protected_pick, nullptr, 3),
                "a matching effect uses the first draw, including stream zero");
        PlayerBreak mine{who, at, true, 36, false, 3};
        w.step({SetPlayerSlot{who, 36, plain}, place(at, blocks::stone()), SetPlayerSlot{who, 36, protected_pick}, mine});
        require(slot() == protected_pick && state_at(w.saved.state, at).is_air(), "newly equipped tool is protected");
        mine.wear_stream = 0;
        w.step({place(at, blocks::stone()), mine, mine});
        require(slot().damage == 1, "pay once even with a second rejected attempt");
        mine.wear_stream = 3;
        w.step({SetPlayerSlot{who, 36, plain}, place(at, blocks::stone()), mine});
        require(slot() == ItemStack{pick, 1, 1}, "a plain replacement never inherits the exemption");
        w.step({place(at, blocks::stone()), PlayerBreak{who, at, true, 36, true}});
        require(slot().damage == 1, "legacy decision remains authoritative");
        w.recover();

        const auto type = registry::find_block(b.schema.content_release, "pumpkin");
        const auto pumpkin = BlockState::registered(registry::state_of(*type, {}).value());
        const auto shears = items::by_name("minecraft:shears").value();
        const auto last = static_cast<std::uint16_t>(items::info(shears)->max_damage - 1);
        const auto protected_shears = named(shears, 1, "protected", last, b.protocol);
        PlayerUse use{who, 36, at, Direction::north};
        use.survival = true;
        use.wear_stream = 3;
        w.step({SetPlayerSlot{who, 36, protected_shears}, place(at, pumpkin), use});
        require(slot() == protected_shears && state_at(w.saved.state, at) != pumpkin, "carve with exemption");
        use.wear_stream = 0;
        w.step({place(at, blocks::stone()), use});
        require(slot() == protected_shears, "no wear for an inert action");
        w.step({place(at, pumpkin), use});
        require(slot().empty() && state_at(w.saved.state, at) != pumpkin, "consume the last point after success");
        w.recover();
    }
}

CIRCUIT_TEST("player shears carve and harvest in either hand across checkpoints and replay") {
    constexpr BlockPos target{7, 1, 6};
    constexpr Vec3 home{7.5, 1, 10.5};
    const auto seeds = items::by_name("minecraft:pumpkin_seeds").value();
    const auto comb = items::by_name("minecraft:honeycomb").value();
    const auto shears = items::by_name("minecraft:shears").value();
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        for (auto hand : {hotbar_first, offhand_slot}) for (bool sneak : {false, true}) for (bool survival : {true, false}) {
            Actions w(id);
            const auto state = [&](std::string_view name, std::vector<registry::Property> props) {
                const auto type = registry::find_block(w.bundle.schema.content_release, name).value();
                return BlockState::registered(registry::state_of(type, props).value());
            };
            const auto hive = [&](std::string_view name, std::string value) {
                return state(name, {{"facing", "south"}, {"honey_level", std::move(value)}});
            };
            w.step({PlayerPresence{who, home}, PlayerMode{who, static_cast<std::uint8_t>(!survival)},
                    SetPlayerSlot{who, hotbar_first, {shears, 1}}});
            if (hand == offhand_slot) w.step({SwapHands{who, hotbar_first}});
            const auto other = hand == offhand_slot ? hotbar_first : offhand_slot;
            unsigned damage = 0, seed_count = 0, comb_count = 0;
            const auto check_use = [&](BlockState before, Direction face, BlockState after, unsigned drops) {
                PlayerUse use{who, hand, target, face, Direction::south, Direction::south, sneak, survival, 3, 3};
                if (survival) use.wear_stream = 0;
                w.step({command(target, before), use});
                const bool success = !sneak && drops != 0;
                if (success && survival) ++damage;
                if (success && drops == 4) seed_count += 4;
                if (success && drops == 3) comb_count += 3;
                const auto p = w.server->player(who).value();
                require(p.slots[other].empty() && p.slots[hand].item == shears && p.slots[hand].count == 1 &&
                        p.slots[hand].damage == damage, "charge only the hand that used the tool");
                require(state_at(w.saved.state, target) == (success ? after : before), "face, shift and honey level");
                require(count_items(w.saved.state, seeds) == seed_count && count_items(w.saved.state, comb) == comb_count,
                        "four seeds or three pieces of honeycomb per use");
            };
            check_use(state("pumpkin", {}), Direction::south, state("carved_pumpkin", {{"facing", "south"}}), 4);
            check_use(state("pumpkin", {}), Direction::up, state("carved_pumpkin", {{"facing", "north"}}), 4);
            w.recover();
            for (const auto name : {"beehive", "bee_nest"})
                check_use(hive(name, "5"), Direction::south, hive(name, "0"), 3);
            check_use(hive("beehive", "3"), Direction::south, hive("beehive", "3"), 0);
            w.recover();
        }
    }
}

CIRCUIT_TEST("an offhand use at the last durability point follows the stack at execution") {
    auto data = std::make_shared<GameData>();
    data->enchantments_of = [](const auto&, bool) {
        return std::vector<std::pair<std::uint32_t, int>>{{3, 1}};
    };
    data->enchantment_effects[3].item_damage.emplace_back().chance.a = 1;
    const auto shears = items::by_name("minecraft:shears").value();
    const auto last = static_cast<std::uint16_t>(items::info(shears)->max_damage - 1);
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(id, data);
        constexpr BlockPos at{4, 1, 2};
        const auto protected_tool = named(shears, 1, "protected", last, w.bundle.protocol);
        const ItemStack plain{shears, 1, last};
        const auto pumpkin = registry_block("pumpkin");
        PlayerUse use{who, offhand_slot, at, Direction::east, Direction::north, Direction::north, false, true, 3, 3};
        use.wear_stream = 1;
        w.step({PlayerPresence{who, {4.5, 1, 6.5}}, PlayerMode{who, 0}, SetPlayerSlot{who, 36, protected_tool},
                SetPlayerSlot{who, offhand_slot, plain}});
        w.step({command(at, pumpkin), SwapHands{who}, use});
        const auto first = w.server->player(who).value();
        require(first.slots[offhand_slot] == protected_tool && first.slots[36] == plain &&
                state_at(w.saved.state, at) != pumpkin, "newly equipped tool is spared");
        w.step({command(at, pumpkin), SwapHands{who}, use});
        const auto last_use = w.server->player(who).value();
        require(last_use.slots[offhand_slot].empty() && last_use.slots[36] == protected_tool &&
                state_at(w.saved.state, at) != pumpkin, "break only the plain tool");
        w.recover();
    }
}
} // namespace
