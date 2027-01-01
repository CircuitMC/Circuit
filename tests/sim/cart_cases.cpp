// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include <circuit/gameplay/bonus_chest.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include "../../src/gameplay/cart.hpp"

namespace {
using namespace circuit::test;
using namespace circuit::gameplay::blocks;
constexpr auto games = {"java-1.21.4", "java-1.21.8"};
constexpr auto surface = DimensionId::overworld;
constexpr BlockPos rail_pos{7, 64, 7};
constexpr auto base = rail_pos.relative(Direction::down);
constexpr auto above = rail_pos.relative(Direction::up);
constexpr PlayerKey rider{19, 12};

SummonEntity freight(bool hopper, unsigned amount = 0) {
    SummonEntity c{hopper ? "minecraft:hopper_minecart" : "minecraft:chest_minecart", {7.5, 64.0625, 7.5}, {}};
    auto& slots = c.cart.emplace().slots;
    slots.resize(hopper ? 5 : 27);
    if (amount) slots.front() = {items::stone, static_cast<std::uint8_t>(amount)};
    return c;
}

struct Track : dispenser::Rack {
    explicit Track(const char* game, RailKind kind = RailKind::rail) : Rack(game, surface) {
        step({place(base, stone()), place(rail_pos, rail(kind))});
    }
    CartRecord cargo() const {
        const auto cart = strict->entity(surface, {1});
        require(cart && cart->kind == EntityKind::minecart && cart->minecart().load, "live freight cart");
        return cart->minecart().load;
    }
    // Between the commands and the rest of a tick only the receipt shows the
    // cart: the world itself is readable again when the tick is complete.
    static CartRecord cargo(const circuit::runtime::CommandPrefix& result) {
        const auto it = result.carts.find({surface, EntityId{1}});
        require(it != result.carts.end() && it->second.kind == EntityKind::minecart, "cart in the receipt");
        return it->second.minecart().load;
    }
    void join() {
        step({place({6, 63, 7}, stone()), PlayerPresence{rider, {6.5, 64, 7.5}}, PlayerMode{rider, 0}});
    }
};

struct CartReward final : RewardTable {
    const std::string& sequence() const noexcept override { static const std::string name{"lab:freight"}; return name; }
    SequenceIdHash sequence_hash() const noexcept override { return {}; }
    std::optional<std::vector<ItemStack>> roll(const GameData&, RewardRandom&, const RewardContext&) const override {
        return std::vector<ItemStack>{{items::rail, 6}, {items::torch, 2}};
    }
};

CIRCUIT_TEST("a sealed cart opens on a real access, persists once and can spill without a shell") {
    for (auto game : games) {
        Track t(game);
        const auto data = std::make_shared<GameData>();
        data->reward_tables["lab:freight"] = std::make_shared<CartReward>();
        t.options.data = data;
        t.open(t.strict->dump());
        t.join();
        auto c = freight(false);
        c.cart->loot = VehicleLoot{"lab:freight", -3571};
        const auto empty = t.strict->dump();
        const auto initial = t.step({c});
        const auto record = t.cargo();
        const auto expected = circuit::gameplay::detail::bonus_contents(data.get(), record->loot, 27);
        require(record->loot.seed == -3571 && record->slots == std::vector<ItemStack>(27), "sealed on spawn");
        constexpr EntityId id{1};
        t.step({ContainerClick{rider, {}, 0, 0, 0, false, {}, {}, -1, id}});
        require(t.cargo() == record && !of_kind(t.strict->events(), TraceKind::command_rejected).empty(),
                "reject clicks that bypass the open");
        t.step({PlayerMode{rider, 3}, PlayerCart{rider, id}});
        require(t.cargo() == record && !of_kind(t.strict->events(), TraceKind::command_rejected).empty(),
                "spectating cannot generate a reward");
        t.open(initial);
        const auto opened = t.step({PlayerCart{rider, id}});
        require(!t.cargo()->loot && t.cargo()->slots == expected && record->loot &&
                !of_kind(t.strict->events(), TraceKind::cart_slot_changed).empty(), "single private draw");
        t.open(opened);
        t.step({PlayerCart{rider, id}});
        require(t.cargo()->slots == expected && of_kind(t.strict->events(), TraceKind::cart_slot_changed).empty(),
                "no reroll or duplicate inventory events");
        t.open(initial);
        const auto cleared = t.step({SetGameRule{"doEntityDrops", false}, RemoveEntity{id}});
        unsigned rails = 0, lights = 0;
        for (const auto& e : cleared.overworld().entities) {
            require(e.kind == EntityKind::item, "no vehicle remains");
            const auto& s = e.item().stack;
            if (s.item == items::rail) rails += s.count;
            else if (s.item == items::torch) lights += s.count;
            else require(false, "unexpected shell or contents");
        }
        require(rails == 6 && lights == 2, "unopened cargo conserved");

        t.open(empty);
        c.cart->loot->seed = 0;
        const auto shared = t.step({c});
        require(shared.overworld().sequences.empty(), "summon leaves world sequence untouched");
        t.step({PlayerMode{rider, 3}, PlayerCart{rider, id}});
        require(t.strict->dump().overworld().sequences.empty(), "denied access does not start a sequence");
        t.open(shared);
        const auto first = t.step({PlayerCart{rider, id}});
        const auto& streams = first.overworld().sequences;
        require(streams.size() == 1 && streams.front().first == "lab:freight" && !t.cargo()->loot,
                "unseeded table and slot shuffle use the world sequence");
        t.open(first);
        require(t.step({PlayerCart{rider, id}}).overworld().sequences == streams, "do not draw on reopen");
    }
}

CIRCUIT_TEST("opening a cart forgets a drag that was begun in the own window") {
    for (auto game : games) {
        Track t(game);
        t.join();
        const auto own = [](std::int16_t slot, std::uint8_t mode = 0, std::uint8_t button = 0) {
            return ContainerClick{rider, {}, slot, button, mode, false, {}, {}};
        };
        t.step({freight(false), SetPlayerSlot{rider, 40, {items::stone, 12}}, own(40)});
        const auto begun = t.step({own(-999, 5, 0), own(10, 5, 1), own(11, 5, 1)});
        require(begun.players.front().drag_slots.size() == 2, "two slots collected");
        constexpr EntityId id{1};
        const auto opened = t.step({PlayerCart{rider, id}});
        require(opened.players.front().drag_stage == 0 && opened.players.front().drag_slots.empty(), "forgotten");
        const auto ended = t.step({ContainerClick{rider, {}, -999, 2, 5, false, {}, {}, -1, id}});
        require(ended.players.front().cursor == ItemStack{items::stone, 12} && t.cargo()->slots == std::vector<ItemStack>(27),
                "the cart takes no share");
    }
}
CIRCUIT_TEST("hopper cart transfers one item per tick and applies the actual load to rail drag and detector fullness") {
    for (auto game : games) {
        Track t(game);
        auto state = t.step({place(above, barrel(Direction::north)), insert(above, 0, items::stone, 4), freight(true)});
        const auto count = t.cargo()->slots[0].count;
        require(count <= 1 && block_entity_at(state, above)->slots[0].count + count == 4, "spawn turn conservation");
        for (int i = 1; i <= 3; ++i) {
            state = t.step();
            require(t.cargo()->slots[0].count == count + i &&
                    block_entity_at(state, above)->slots[0].count + count + i == 4 &&
                    of_kind(t.strict->events(), TraceKind::cart_slot_changed).size() == 1, "no hopper cooldown");
        }
        t.open(state);
        t.step();
        require(t.cargo()->slots[0] == ItemStack{items::stone, 4}, "resumed collection");

        Track moving(game);
        auto cart = freight(true, 32);
        cart.velocity.x = 0;
        cart.velocity.z = .1;
        moving.step({cart});
        const auto first = moving.strict->entity(surface, {1}).value();
        moving.step();
        const auto second = moving.strict->entity(surface, {1}).value();
        require(circuit::gameplay::detail::cart::fullness(*moving.cargo()) == 2 &&
                second.velocity.z == first.velocity.z * static_cast<double>(.98f + 13 * .001f), "half a first stack");
        auto loaded = *moving.cargo();
        loaded.slots[0].count = 64;
        require(circuit::gameplay::detail::cart::fullness(loaded) == 3, "one full slot of five");
        loaded.slots[1] = loaded.slots[0];
        require(circuit::gameplay::detail::cart::fullness(loaded) == 6, "two full slots of five");
        loaded.type = CartType::chest;
        loaded.slots.resize(27);
        loaded.slots[1] = {};
        require(circuit::gameplay::detail::cart::fullness(loaded) == 1, "different slot denominator");
    }
}

CIRCUIT_TEST("activator rails disable hopper collection immediately and an idle rail enables it again") {
    for (auto game : games) {
        Track t(game, RailKind::activator);
        constexpr BlockPos power{8, 64, 7};
        t.step({place(power, redstone_block()), place(above, barrel(Direction::north)),
                insert(above, 0, items::stone, 5), freight(true)});
        t.step();
        require(t.cargo()->disabled && t.cargo()->slots.front().empty(), "no item on a powered activator");
        t.step({place(power, air())});
        t.step();
        require(!t.cargo()->disabled && !t.cargo()->slots.front().empty(), "resumes collection without moving");
    }
}

CIRCUIT_TEST("a moving inventory prefix validates its target and preserves the cursor and replay order") {
    for (auto game : games) {
        Track t(game);
        t.join();
        auto before = t.step({freight(false, 17)});
        const auto invoke = [&](std::vector<CommandBody> batch) {
            const auto commands = t.admit(std::move(batch), [](std::size_t) { return surface; });
            const auto r = t.strict->apply_command_prefix(commands);
            require(t.oracle->apply_command_prefix(commands) == r, "identical receipt and immutable cart images");
            return r;
        };
        constexpr EntityId id{1};
        const auto open = invoke({PlayerCart{rider, id}});
        require(open.carts.size() == 1 && open.events.front().kind == TraceKind::command_applied, "open a nearby chest");
        auto click = ContainerClick{rider, {}, 0, 0, 0, false, {}, {}, -1, id};
        const auto move = invoke({click});
        require(move.slots.size() == 1 && move.slots[0].value == ItemStack{items::stone, 17} &&
                move.carts.at({surface, id}).minecart().load->slots.front().empty(), "remote slot to cursor");
        require(open.carts.at({surface, id}).minecart().load->slots.front().count == 17, "birth inventory is immutable");
        click.cart = {99};
        const auto invalid = invoke({click});
        require(invalid.carts.empty() && invalid.slots.empty() && invalid.events.front().kind == TraceKind::command_rejected,
                "stale entity number cannot address a block window");
        const auto closed = invoke({CloseContainer{rider, {}, {}, false, {}, id}});
        require(closed.cart_births.empty() && closed.carts.empty(), "no drops with free space");
        const auto state = t.step();
        const auto inv = t.strict->player(rider).value();
        require(inv.cursor.empty() && std::ranges::count(inv.slots, ItemStack{items::stone, 17}) == 1 &&
                t.cargo()->slots.front().empty(), "returned once");
        t.open(before);
        const auto replayed = t.step({PlayerCart{rider, id}, ContainerClick{rider, {}, 0, 0, 0, false, {}, {}, -1, id},
                                    click, CloseContainer{rider, {}, {}, false, {}, id}});
        require(replayed == state, "closed frame matches the same actions without the prefix");
    }
}

CIRCUIT_TEST("cart break spills contents before retirement, with a shell only when enabled and not creative") {
    for (auto game : games) for (bool shells : {false, true}) for (bool creative : {false, true}) {
        Track t(game);
        t.join();
        t.step({PlayerMode{rider, static_cast<std::uint8_t>(creative)}, SetGameRule{"doEntityDrops", shells},
                SetPlayerSlot{rider, hotbar_first, {items::diamond_sword, 1}}, freight(false, 54)});
        const auto commands = t.admit({PlayerCart{rider, {1}, 0, true, 90}}, [](std::size_t) { return surface; });
        const auto r = t.strict->apply_command_prefix(commands);
        require(t.oracle->apply_command_prefix(commands) == r && r.carts.empty(), "same destruction snapshot");
        bool retired{};
        int count{}, carts{};
        std::size_t next{};
        for (const auto& e : r.events) {
            if (e.kind == TraceKind::entity_removed && e.a == 1) retired = true;
            if (e.kind != TraceKind::entity_spawned) continue;
            const auto& birth = r.cart_births.at(next++);
            const auto stack = birth.saved_stack();
            if (retired) {
                require(stack.item == items::chest_minecart && stack.count == 1, "only the shell follows retirement");
                ++carts;
            } else {
                require(stack.item == items::stone && stack.count <= 30, "cargo splits before removal");
                count += stack.count;
            }
        }
        require(retired && count == 54 && carts == (shells && !creative) && next == r.cart_births.size(),
                "doEntityDrops gates the shell while the cargo always drops");
        t.step();
        require(t.strict->player(rider)->slots[hotbar_first].damage == 0, "hitting a cart does not wear the sword");
    }
}

CIRCUIT_TEST("a mobile cage waits for a player and resets without spawning an unspecified mob") {
    for (auto game : games) {
        Track t(game);
        SummonEntity cage{"minecraft:spawner_minecart", {7.5, 64.0625, 7.5}, {}};
        auto& spawn = cage.cart.emplace().cage.emplace();
        spawn.delay = 1;
        spawn.min_delay = spawn.max_delay = 13;
        t.step({cage});
        t.step();
        require(t.cargo()->cage->delay == 1, "does not run without a player");
        t.join();
        require(t.cargo()->cage->delay == 0, "active cage counts down");
        t.step();
        require(t.cargo()->cage->delay == 13 &&
                of_kind(t.strict->events(), TraceKind::cart_spawner_reset).size() == 1 &&
                of_kind(t.strict->events(), TraceKind::entity_spawned).empty(), "empty cage restart");
    }
}
SummonEntity device(CartDevice payload) {
    auto drive = freight(false);
    drive.type = std::holds_alternative<FurnaceCart>(payload) ? "minecraft:furnace_minecart" : "minecraft:tnt_minecart";
    drive.cart->slots.clear();
    drive.cart->device = payload;
    return drive;
}

void first_cart_turn(Track& t, SummonEntity spawn) {
    t.step({spawn});
    if (!t.strict->entity(surface, {1}).value().tick_count) t.step();
    require(t.strict->entity(surface, {1}).value().tick_count == 1, "one minecart action");
}

CIRCUIT_TEST("experimental carts consume speed once and publish intermediate detector and curve crossings") {
    for (auto game : games) {
        Track t(game);
        const auto enable = std::make_shared<GameData>();
        enable->minecart_improvements = true;
        t.options.data = enable;
        t.open(t.strict->dump());
        constexpr auto east = RailShape::east_west;
        for (int x = 4; x <= 13; ++x) {
            if (x == 7) continue;
            t.step({place({x, 63, 7}, stone()),
                    place({x, 64, 7}, rail(x == 9 ? RailKind::detector : RailKind::rail, east))});
        }
        first_cart_turn(t, freight(false));
        const auto car = [&](double speed, int limit) {
            auto start = t.strict->dump();
            auto& e = start.level(surface).entities.front();
            e.minecart() = {};
            e.position = {7.5, 64, 7.5};
            e.velocity = {speed, 0, 0};
            e.on_ground = false;
            e.tick_count = 0;
            set_game_rule(t.bundle, start.game_rules, {"minecartMaxSpeed", limit});
            return start;
        };
        const auto before = car(4., 100);
        t.open(before);
        const auto after = t.step();
        const auto path = t.strict->cart_path(surface, {1});
        require(path.size() == 6 && std::ranges::equal(path, t.oracle->cart_path(surface, {1})),
                "alignment, four boundaries and the remaining fraction");
        require(std::abs(path.back().position.x - 11.4) < 1.e-8 && path.back().velocity.x == 3.9 &&
                path.front().position.y == 64.1 && path.front().weight == .1f &&
                t.strict->block(surface, {9, 64, 7}).value().flag(), "crossing powers even after leaving this cell");
        t.open(after);
        require(t.strict->cart_path(surface, {1}).empty(), "motion samples never survive restore");
        t.open(before);
        require(t.step() == after, "movement and detector schedule replay");
        t.open(car(.9, 8));
        t.step({SetGameRule{"minecartMaxSpeed", 0}});
        const auto travel = t.strict->entity(surface, {1}).value();
        require(std::abs(travel.position.x - 7.9) < 1.e-9 && std::abs(travel.velocity.x - .4) < 1.e-9, "illegal limit does not alter the default");
        t.step({SetGameRule{"minecartMaxSpeed", 1}});
        require(std::abs(t.strict->entity(surface, {1})->velocity.x - .05) < 1.e-9, "minimum legal limit takes effect on admission");
        t.step({place({10, 64, 7}, air()), place({9, 64, 7}, air()), place({8, 64, 7}, air())});
        for (int z = 8; z <= 11; ++z) t.step({place({8, 63, z}, stone()), place({8, 64, z}, rail())});
        t.step({place({8, 64, 7}, rail(RailKind::rail, RailShape::south_west))});
        t.open(car(1.7, 40));
        t.step();
        const auto bend = t.strict->cart_path(surface, {1});
        require(bend.size() == 4 && bend.back().position.x == 8.5 &&
                std::abs(bend.back().position.z - 8.450393218672032) < 1.e-7 &&
                bend[2].velocity.z > bend[2].velocity.x && bend.back().yaw == 270.f,
                "one diagonal chord then south with the same scalar velocity");
    }
}

CIRCUIT_TEST("a ridden horse can approach the shifted face of a bamboo stalk") {
    for (auto game : games) {
        dispenser::Rack t(game, surface);
        const auto block = [&](std::string_view name) {
            const auto id = registry::find_block(t.bundle.schema.content_release, name).value();
            return BlockState::registered(registry::block(id).default_state);
        };
        t.step({SetGameRule{"randomTickSpeed", 0}, place({4, 0, 1}, stone()), place({4, 0, 2}, stone()),
                place({4, 0, 3}, stone()), place({4, 0, 4}, block("dirt"))});
        SpawnGroundMob horse{.species = GroundSpecies::horse, .position = {4.4, 1., 2.5},
                             .health = 53.f, .no_ai = true};
        auto& gear = horse.equipment.emplace(EquipmentProfile::initial(horse.species));
        std::get<MountData>(gear.data).tame = true;
        gear.at(GearSlot::saddle) = {items::saddle, 1};
        gear.drop[7] = t.bundle.protocol == 769 ? 0.f : 2.f;
        t.step({place({4, 1, 4}, block("bamboo")), horse, PlayerPresence{rider, {4.4, 1., 1.5}}, PlayerMode{rider, 0}});
        constexpr EntityId id{1};
        t.step({PlayerUseAnimal{rider, id, 0, true}});
        require(t.strict->player(rider)->avatar->vehicle == id, "mounted on the horse");
        // In both offset_shapes recordings e44 stops at z=4.497916668653488.
        // Its half width is .125, so the stalk starts at z=4.622916668653488.
        const auto ride = [&](double z) {
            t.step({PlayerMount{rider, id, PlayerMount::Action::move, 1, {4.4, 1., z}}});
            return t.strict->entity(surface, id)->position.z;
        };
        require(ride(3.8) == 3.8 && of_kind(t.strict->events(), TraceKind::command_rejected).empty(),
                "the horse fits in the gap before the stalk");
        require(ride(4.) == 3.8 && of_kind(t.strict->events(), TraceKind::command_rejected).size() == 1,
                "the horse cannot enter the stalk");
    }
}

CIRCUIT_TEST("passenger drag, activator ejection and mutually exclusive seats") {
    for (auto game : games) for (bool newer : {false, true}) {
        Track t(game);
        const auto data = std::make_shared<GameData>();
        data->minecart_improvements = newer;
        t.options.data = data;
        t.open(t.strict->dump());
        t.join();
        t.step({place({7, 63, 8}, stone()), place({7, 64, 8}, rail(RailKind::activator)),
                place({8, 64, 8}, redstone_block())});
        t.step({SummonEntity{"minecraft:minecart", {7.5, 64., 7.5}, {}}});
        t.step({PlayerBoat{rider, {1}, PlayerBoat::Action::board}});
        auto state = t.strict->dump();
        auto& e = state.level(surface).entities.front();
        require(e.minecart().ride.read().seats[0].player == rider, "passenger boards");
        e.velocity.z = .2;
        t.open(state);
        t.step();
        const auto next = t.strict->entity(surface, {1}).value();
        require(std::abs(next.velocity.z - .1994) < 1.e-8 &&
                std::abs(next.position.z - (newer ? 7.6994 : 7.65)) < 1.e-8, "occupant changes drag and travel");
        t.step({PlayerBoat{rider, {1}, PlayerBoat::Action::rail_input, 1}});
        const auto held = t.strict->dump();
        require(held.level(surface).entities.front().minecart().input == 1, "live input is a checkpoint field");
        t.open(held);
        for (int step = 0; step < 6; ++step) t.step();
        require(!t.strict->player(rider)->avatar->vehicle.value &&
                !t.strict->entity(surface, {1})->minecart().input, "powered activator clears passenger and input");
        auto conflict = state;
        conflict.level(surface).entities.front().minecart().ride.edit().seats[1].creature = {8};
        require(entity_payload_fault(conflict.level(surface).entities.front()).has_value(), "second seat is invalid");
    }
}

CIRCUIT_TEST("a restored furnace cart keeps its momentum through the first limited step") {
    // carts_at_work, e4 at ticks 4 and 5 on both servers.
    for (auto game : games) {
        Track t(game);
        t.step({place({7, 63, 2}, stone()), place({7, 63, 3}, stone()),
                place({7, 64, 2}, rail()), place({7, 64, 3}, rail())});
        auto cart = device(FurnaceCart{300, 0., .1});
        cart.position.z = 2.5;
        cart.velocity.z = .05;
        first_cart_turn(t, cart);
        t.step();
        const auto before = t.step();
        const auto& moving = before.overworld().entities.front();
        require(std::abs(moving.position.z - 2.8409562331436184) < 1.e-12 &&
                std::abs(moving.velocity.z - .23004512600139063) < 1.e-12, "momentum exceeds the step limit");
        const auto after = t.step();
        const auto& next = after.overworld().entities.front();
        require(std::abs(next.position.z - 3.0409562331436186) < 1.e-12 &&
                std::abs(next.velocity.z - .27125552985888207) < 1.e-12, "a .2 step with more momentum");
        t.open(before);
        require(t.step() == after, "the saved push and rail velocity produce the same step");
    }
}

CIRCUIT_TEST("powered cart applies the old push before consuming its last unit and retains its projected speed") {
    for (auto game : games) {
        Track t(game);
        first_cart_turn(t, device(FurnaceCart{2, 0, -1}));
        auto drive = std::get<FurnaceCart>(t.cargo()->device);
        auto current = t.strict->entity(surface, {1}).value();
        require(drive.fuel == 1 && drive.burning && current.position.z == 7.5 &&
                current.velocity.z == -.96, "the first movement follows the first acceleration");
        const auto before = t.strict->dump();
        const auto coast = t.step();
        drive = std::get<FurnaceCart>(t.cargo()->device);
        current = t.strict->entity(surface, {1}).value();
        require(drive == FurnaceCart{} && current.position.z == 7.3 &&
                std::abs(current.velocity.z + 1.696447750168658) < 1e-12,
                "displacement is capped separately from momentum");
        t.open(before);
        require(t.step() == coast, "last burning turn resumes exactly");
        t.step();
        require(std::abs(t.strict->entity(surface, {1})->velocity.z + 1.59601804335867) < 1e-12,
                "unpowered furnace retains its own drag");
    }
}

CIRCUIT_TEST("furnace cart fueling on a paused world redirects both hands and respects the coal threshold") {
    for (auto game : games) for (const bool creative : {false, true}) {
        Track t(game);
        t.join();
        t.step({PlayerMode{rider, static_cast<std::uint8_t>(creative)},
                SetPlayerSlot{rider, hotbar_first, {items::coal, 2}},
                SetPlayerSlot{rider, offhand_slot, {items::charcoal, 2}}, device(FurnaceCart{})});
        const auto use = [&](std::uint8_t hand) {
            const auto batch = t.admit({PlayerCart{rider, {1}, hand, false, 0, true}},
                                       [](std::size_t) { return surface; });
            const auto result = t.strict->apply_command_prefix(batch);
            require(result == t.oracle->apply_command_prefix(batch) &&
                    result.events.front().kind == TraceKind::command_applied, "same fueling receipt");
            return result;
        };
        const auto first = use(1);
        require(first.slots.size() == static_cast<std::size_t>(!creative), "only a survival charcoal debit");
        require(std::get<FurnaceCart>(Track::cargo(first)->device) == FurnaceCart{3600, 1, 0},
                "push points away from the player before burning is visible");
        require(std::get<FurnaceCart>(Track::cargo(use(0))->device).fuel == 7200, "both hands contribute separately");
        t.step();
        require(t.strict->player(rider)->slots[hotbar_first].count == 1 + creative &&
                t.strict->player(rider)->slots[offhand_slot].count == 1 + creative, "one coal from each hand");
        require(std::get<FurnaceCart>(t.cargo()->device).burning, "entity clock publishes the hot flag");
        const auto running = t.strict->dump();
        for (const int remaining : {28400, 28401}) {
            auto edited = running;
            auto& load = edited.level(surface).entities.front().minecart().load;
            auto before = *load;
            before.device = FurnaceCart{static_cast<std::int16_t>(remaining), 0, -1, true};
            load = CartRecord(std::move(before));
            t.open(edited);
            const bool added = remaining == 28400;
            const auto result = use(0);
            require(result.slots.size() == static_cast<std::size_t>(added && !creative), "no partial fuel acceptance");
            const auto after = std::get<FurnaceCart>(Track::cargo(result)->device);
            require(after.fuel == remaining + (added ? 3600 : 0) && after.push_x == 1 && after.push_z == 0,
                    "a full furnace still redirects");
        }
    }
}

CIRCUIT_TEST("powered activator decrements the initial TNT cart fuse immediately and protects rails on the final turn") {
    for (auto game : games) {
        Track t(game, RailKind::activator);
        t.step({place({8, 64, 7}, redstone_block())});
        first_cart_turn(t, device(ExplosiveCart{-1, 2, 0}));
        require(std::get<ExplosiveCart>(t.cargo()->device).fuse == 79 &&
                of_kind(t.strict->events(), TraceKind::cart_primed).size() == 1,
                "status and ignition sound belong to one activation");
        for (int i = 78; i >= 0; --i) {
            t.step();
            require(std::get<ExplosiveCart>(t.cargo()->device).fuse == i &&
                    of_kind(t.strict->events(), TraceKind::cart_primed).empty(), "no repeated rail ignition");
        }
        const auto armed = t.strict->dump();
        const auto after = t.step();
        require(!t.strict->entity(surface, {1}) &&
                of_kind(t.strict->events(), TraceKind::explosion).size() == 1 &&
                t.strict->block(surface, rail_pos)->is(BlockType::rail) && t.strict->block(surface, base) == stone(),
                "the turn after zero removes the cart and preserves the track");
        t.open(armed);
        require(t.step() == after, "a cold zero fuse explodes once");
    }
    Track quiet("java-1.21.8", RailKind::activator);
    quiet.step({SetGameRule{"tntExplodes", false}, place({8, 64, 7}, redstone_block())});
    first_cart_turn(quiet, device(ExplosiveCart{1}));
    quiet.step();
    require(!quiet.strict->entity(surface, {1}) && of_kind(quiet.strict->events(), TraceKind::explosion).empty(),
            "772 retires a zero fuse without exploding when disabled");
}

CIRCUIT_TEST("a lethal strike distinguishes idle TNT drops from fast TNT priming at the horizontal speed boundary") {
    for (auto game : games) for (const double speed : {.09999, .1}) {
        Track t(game);
        t.join();
        auto before = t.step({SetPlayerSlot{rider, hotbar_first, {items::diamond_sword, 1}}, device(ExplosiveCart{})});
        before.level(surface).entities.front().velocity = {0, 0, speed};
        t.open(before);
        const auto commands = t.admit({PlayerCart{rider, {1}, 0, true, 90}}, [](std::size_t) { return surface; });
        const auto r = t.strict->apply_command_prefix(commands);
        require(r == t.oracle->apply_command_prefix(commands), "same damage snapshots");
        if (speed < .1) {
            require(!r.carts.contains({surface, EntityId{1}}) && r.cart_births.size() == 1 &&
                    r.cart_births.front().saved_stack().item == items::tnt_minecart, "idle shell");
        } else {
            const auto cargo = Track::cargo(r);
            const int fuse = std::get<ExplosiveCart>(cargo->device).fuse;
            require(r.cart_births.empty() && fuse >= 0 && fuse <= 38 && cargo->damage == 70.f &&
                    of_kind(r.events, TraceKind::cart_primed).size() == 1, "one short fuse, no shell");
        }
    }
}
} // namespace
