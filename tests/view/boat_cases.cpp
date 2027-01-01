// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/sound_cue.hpp"
#include <format>
#include <circuit/gameplay/items.hpp>
#include "../support/engine_under_test.hpp"
#include <array>

namespace circuit::test::avatar {
namespace {
int launch(Host& h, bool chest) {
    h.join();
    h.tick();
    h.selected({});
    SummonEntity boat{chest ? "minecraft:bamboo_chest_raft" : "minecraft:oak_boat", {.5, 1., 2.5}, {}};
    auto& shell = boat.boat.emplace();
    shell.no_gravity = true;
    if (chest) shell.slots.resize(27);
    h.tick({boat});
    const auto frames = h.selected({h.packet("add_entity")});
    require(frames.size() == 1, "one boat appearance");
    return protocol::open_packet(frames.front())->fields.varint().value();
}
void board(Host& h, int number) {
    h.input(h.play("interact").varint(number).varint(0).varint(0).boolean(false).take());
}
void leave_boat(Host& h) {
    if (h.bundle.protocol == 769) h.input(h.play("player_command").varint(1).varint(0).varint(0).take());
    else h.input(h.play("player_input").u8(0x20).take());
}
void check_seat(Host& h, int number, bool boarding) {
    const auto frames = h.selected({h.packet("player_position"), h.packet("set_passengers")});
    require(frames.size() == 2, "one correction and one seat change");
    const std::array<std::int32_t, 1> rider{1};
    require(frames[boarding ? 1 : 0] == h.wire.passengers(number, std::span{rider}.first(boarding ? 1u : 0u)) &&
            protocol::open_packet(frames[boarding ? 0 : 1])->id == h.packet("player_position"),
            "attach after positioning, detach before positioning");
}
}

CIRCUIT_TEST("a lead on a boat uses the player's tracking number without boarding") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        const auto number = launch(h, false);
        h.tick({SetPlayerSlot{player, hotbar_first, {items::lead, 2}}});
        h.selected({});
        board(h, number);
        h.tick();
        auto frames = h.selected({h.packet("set_entity_link"), h.packet("set_passengers")});
        require(frames.size() == 1 && frames.front() == h.wire.entity_link(number, 1) &&
                !h.engine->player(player)->avatar->vehicle.value &&
                h.engine->player(player)->slots[hotbar_first] == ItemStack{items::lead, 1},
                "one debit and a link to this viewer");
        h.tick();
        require(h.selected({h.packet("set_entity_link")}).empty(), "unchanged links are quiet");
        board(h, number);
        h.tick();
        frames = h.selected({h.packet("set_entity_link"), h.packet("set_passengers")});
        require(frames.size() == 1 && frames.front() == h.wire.entity_link(number, 0) &&
                h.engine->player(player)->slots[hotbar_first] == ItemStack{items::lead, 1},
                "release precedes another use of the held lead");
    }
}

CIRCUIT_TEST("minecart riding follows the server trajectory and samples direction independently from shift") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        h.selected({});
        h.tick({place({0, 0, 2}, blocks::stone()), place({0, 1, 2}, blocks::rail()),
                SummonEntity{"minecraft:minecart", {.5, 1.0625, 2.5}, {}}});
        const auto frames = h.selected({h.packet("add_entity")});
        require(frames.size() == 1, "passenger cart visible");
        const auto number = protocol::open_packet(frames.front())->fields.varint().value();
        board(h, number);
        h.tick();
        check_seat(h, number, true);
        h.confirm(2);
        const auto id = h.engine->player(player)->avatar->vehicle;
        require(id.value && h.engine->entity(level, id)->minecart().ride.read().seats[0].player == player,
                "cart and player agree on the sole seat");
        h.input(h.play("player_input").u8(1).take());
        h.tick();
        const auto cart = h.engine->entity(level, id).value();
        const auto actor = h.engine->player(player)->avatar.value();
        require(actor.vehicle == id && cart.minecart().input == 1 && cart.position.z > 2.5 &&
                actor.position.z == cart.position.z && actor.position.y == cart.position.y - .4125,
                "forward input propels a stationary passenger cart");
        h.input(h.play("player_input").u8(0).take());
        h.tick();
        require(!h.engine->entity(level, id)->minecart().input, "release clears held controls");
        h.selected({});
        leave_boat(h);
        h.tick();
        check_seat(h, number, false);
        require(!h.engine->player(player)->avatar->vehicle.value &&
                !h.engine->entity(level, id)->minecart().ride.read().active(), "shift leaves the same cart");
    }
}

CIRCUIT_TEST("watercraft update the riding camera on the two sides of the passenger packet") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool chest : {false, true}) {
        Host h(game, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        const auto number = launch(h, chest);
        board(h, number);
        h.tick();
        check_seat(h, number, true);
        h.confirm(2);
        h.input(h.play("paddle_boat").boolean(true).boolean(false).take());
        h.tick();
        const auto id = h.engine->player(player)->avatar->vehicle;
        const auto body = h.engine->entity(level, id);
        require(body && body->boat().chest() == chest && body->boat().ride.read().paddles == 1,
                "first paddle has its own bit on either hull");
        require(h.selected({h.packet("player_position"), h.packet("set_passengers")}).empty(),
                "steering does not reattach passengers");
        leave_boat(h);
        h.tick();
        check_seat(h, number, false);
        require(!h.engine->player(player)->avatar->vehicle.value &&
                !h.engine->entity(level, id)->boat().ride.read().paddles, "leaving releases the oars");
    }
}

CIRCUIT_TEST("a saddled pig tracks the passenger, the boost and one offhand debit") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        h.selected({});
        SpawnAnimal pig{.species = AnimalSpecies::pig, .position = {.5, 0., 2.5}};
        pig.pig.emplace().saddled = true;
        if (h.bundle.protocol == 772) pig.pig->drop = 2.f;
        h.tick({pig, PlayerMode{player, 0}, SetPlayerSlot{player, offhand_slot, {items::carrot_on_a_stick, 1}}});
        const auto frames = h.selected({h.packet("add_entity")});
        require(frames.size() == 1, "one new mount");
        const auto number = protocol::open_packet(frames.front())->fields.varint().value();
        board(h, number);
        h.tick();
        check_seat(h, number, true);
        h.confirm(2);
        const auto id = h.engine->player(player)->avatar->vehicle;
        require(id.value && h.engine->entity(level, id)->animal().pig.read().rider == player, "linked pig");
        for (int i = 0; i < 2; ++i) {
            h.input(h.play("use_item").varint(1).varint(i + 1).f32(0).f32(0).take());
            h.tick();
            const auto actor = h.engine->entity(level, id);
            require(actor->animal().pig.read().remaining && h.engine->player(player)->slots[offhand_slot].damage == 7,
                    "repeated use does not stack boosts");
        }
        leave_boat(h);
        h.tick();
        check_seat(h, number, false);
        require(!h.engine->player(player)->avatar->vehicle.value &&
                h.engine->entity(level, id)->animal().pig.read().rider == PlayerKey{}, "free pig and rider");
    }
}

CIRCUIT_TEST("a saddled strider tracks the passenger, the boost and one offhand debit") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        h.selected({});
        SpawnGroundMob summon{.species = GroundSpecies::strider, .position = {.5, 0., 2.5},
                              .health = 20.f, .no_ai = true};
        auto& gear = summon.equipment.emplace(EquipmentProfile::initial(summon.species));
        gear.at(GearSlot::saddle) = {items::saddle, 1};
        gear.drop[7] = h.bundle.protocol == 769 ? 0.f : 2.f;
        h.tick({summon, PlayerMode{player, 0}, SetPlayerSlot{player, offhand_slot, {items::warped_fungus_on_a_stick, 1}}});
        const auto frames = h.selected({h.packet("add_entity")});
        require(frames.size() == 1, "one new mount");
        const auto number = protocol::open_packet(frames.front())->fields.varint().value();
        board(h, number);
        h.tick();
        check_seat(h, number, true);
        h.confirm(2);
        const auto id = h.engine->player(player)->avatar->vehicle;
        require(id.value && h.engine->entity(level, id)->mob().equipped().riders[0] == player, "linked strider");
        for (int i = 0; i < 2; ++i) {
            h.input(h.play("use_item").varint(1).varint(i + 1).f32(0).f32(0).take());
            h.tick();
            const auto actor = h.engine->entity(level, id);
            require(actor->mob().equipped().remaining && h.engine->player(player)->slots[offhand_slot].damage == 1,
                    "repeated use does not stack boosts");
        }
        leave_boat(h);
        h.tick();
        check_seat(h, number, false);
        require(!h.engine->player(player)->avatar->vehicle.value &&
                h.engine->entity(level, id)->mob().equipped().riders[0] == PlayerKey{}, "free strider and rider");
    }
}

CIRCUIT_TEST("the horse screen sends storage columns and transfers the last occupied cargo slot") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool llama : {false, true}) {
        Host h(game, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        h.selected({});
        SpawnGroundMob summon{.species = llama ? GroundSpecies::llama : GroundSpecies::donkey,
                              .position = {.5, 0., 2.5}, .health = 53.f, .no_ai = true};
        auto& p = summon.equipment.emplace(EquipmentProfile::initial(summon.species));
        auto& pack = std::get<MountData>(p.data);
        pack.tame = true;
        if (llama) pack.strength = 3;
        const auto width = llama ? 3 : 5;
        p.inventory.resize(3 * width);
        p.inventory.back() = {items::stone, 31};
        h.tick({summon});
        const auto frames = h.selected({h.packet("add_entity")});
        require(frames.size() == 1, "visible pack animal");
        const auto number = protocol::open_packet(frames.front())->fields.varint().value();
        board(h, number);
        h.tick();
        check_seat(h, number, true);
        h.confirm(2);
        const auto id = h.engine->player(player)->avatar->vehicle;
        h.input(h.play("player_command").varint(1).varint(h.bundle.protocol == 769 ? 7 : 5).varint(0).take());
        h.tick();
        const auto screen = h.selected({h.packet("horse_screen_open"), h.packet("container_set_content")});
        require(screen.size() == 2 && screen[0] == h.wire.horse_screen(1, number, width), "storage width");
        auto full = protocol::open_packet(screen[1]).value();
        require(full.id == h.packet("container_set_content") && full.fields.varint() == 1, "first pack window");
        (void)full.fields.varint().value();
        require(full.fields.varint() == 38 + width * 3, "equipment, cargo and player slots");
        h.input(h.play("container_click").varint(1).varint(0).i16(1 + width * 3).i8(0)
                    .varint(1).varint(0).u8(0).take());
        h.tick();
        require(h.engine->entity(level, id)->mob().equipped().profile.inventory.back().empty() &&
                h.engine->player(player)->slots[hotbar_first + 8] == ItemStack{items::stone, 31},
                "shift from cargo into the end of the hotbar");
    }
}

CIRCUIT_TEST("horse and camel riding uses live identities, controller actions and the equipment screen") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool camel : {false, true}) {
        Host h(game, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        h.selected({});
        const bool old = h.bundle.protocol == 769;
        SpawnGroundMob summon{.species = camel ? GroundSpecies::camel : GroundSpecies::horse,
                              .position = {.5, 0., 2.5}, .yaw = 90.f, .health = camel ? 32.f : 53.f, .no_ai = true};
        auto& gear = summon.equipment.emplace(EquipmentProfile::initial(summon.species));
        std::get<MountData>(gear.data).tame = true;
        gear.at(GearSlot::saddle) = {items::saddle, 1};
        gear.drop[7] = old ? 0.f : 2.f;
        h.tick({summon});
        const auto frames = h.selected({h.packet("add_entity")});
        require(frames.size() == 1, "visible mount");
        const auto number = protocol::open_packet(frames.front())->fields.varint().value();
        board(h, number);
        h.tick();
        check_seat(h, number, true);
        h.confirm(2);
        const auto id = h.engine->player(player)->avatar->vehicle;
        const auto body = h.engine->entity(level, id);
        require(body && body->mob().equipped().riders[0] == player, "authoritative rider");
        const auto action = [&](int offset, int strength = 0) {
            h.input(h.play("player_command").varint(1).varint((old ? 5 : 3) + offset).varint(strength).take());
        };
        action(0, 90);
        h.tick();
        if (camel) require(h.engine->entity(level, id)->mob().equipped().dash == 54, "dash after one turn");
        action(1);
        action(2);
        h.tick();
        const auto screen = h.selected({h.packet("horse_screen_open")});
        require(screen == std::vector<Bytes>{h.wire.horse_screen(1, number)}, "zero columns and the tracked id");
        auto fields = protocol::open_packet(screen.front())->fields;
        require(fields.varint() == 1 && fields.varint() == 0 && fields.i32() == number && !fields.remaining(),
                "equipment screen fields");
        h.input(h.play("container_close").varint(1).take());
        h.tick();
        leave_boat(h);
        h.tick();
        check_seat(h, number, false);
        require(!h.engine->player(player)->avatar->vehicle.value &&
                h.engine->entity(level, id)->mob().equipped().riders[0] == PlayerKey{}, "both sides detach");
    }
}

CIRCUIT_TEST("a frozen horse armor removal plays the 1.21.8 sound once") {
    Host h("java-1.21.8", portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
    h.join();
    h.tick();
    h.selected({});
    SpawnGroundMob horse{.species = GroundSpecies::horse, .position = {.5, 0., 2.5}, .health = 53.f, .no_ai = true};
    auto& gear = horse.equipment.emplace(EquipmentProfile::initial(horse.species));
    std::get<MountData>(gear.data).tame = true;
    gear.at(GearSlot::body) = {items::iron_horse_armor, 1};
    gear.drop[6] = 2.f;
    h.tick({horse, SetPlayerSlot{player, hotbar_first, {items::shears, 1}}});
    const auto shown = h.selected({h.packet("add_entity")});
    require(shown.size() == 1, "one armored horse");
    const auto number = protocol::open_packet(shown.front())->fields.varint().value();
    runtime::EngineOptions options;
    options.overworld_floor_y = -1;
    const auto baseline = restore_engine(h.bundle, 7, h.engine->dump(), options);
    h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
    h.input(h.play("interact").varint(number).varint(0).varint(0).boolean(false).take());
    h.sessions.process(h.network, h.out, *baseline);
    const auto commands = h.queue.drain();
    const auto receipt = h.engine->apply_command_prefix(commands);
    require(std::ranges::count(receipt.events, TraceKind::armor_shear, &TraceRecord::kind) == 1,
            "the shears remove the armor");
    h.sessions.commit_prefix(commands, receipt);
    const auto sounds = [&](const runtime::Engine& world) {
        h.sessions.publish(world, h.out);
        h.out.flush();
        return std::ranges::count_if(h.selected({h.packet("sound")}), [&](const Bytes& packet) {
            return protocol::open_packet(packet)->fields.varint() ==
                   view::sound_cue("", "item.horse_armor.unequip").holder(h.bundle.protocol);
        });
    };
    require(sounds(*baseline) == 1, "heard while frozen");
    h.engine->advance({});
    require(sounds(*h.engine) == 0, "no echo on the completed tick");
}

CIRCUIT_TEST("frozen boarding and steering bind player and vehicle snapshots and settle only once") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        const auto number = launch(h, false);
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        const auto initial = h.engine->dump();
        const auto baseline = engine_under_test()(h.bundle, 7, options, &initial);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        using Ride = PlayerBoat::Action;
        // The crossing below also moves the driver's tickets. They are no
        // part of a prefix and wait for the tick that settles it.
        std::vector<Command> tickets;
        const auto commit = [&](Ride kind, bool accepted = true) {
            h.sessions.process(h.network, h.out, *baseline);
            auto commands = h.queue.drain();
            const auto rides = std::ranges::stable_partition(commands, [](const Command& c) {
                return !contracts::holds_alternative<AddTicket>(c.body) && !contracts::holds_alternative<RemoveTicket>(c.body);
            });
            tickets.insert(tickets.end(), rides.begin(), rides.end());
            commands.erase(rides.begin(), rides.end());
            require(commands.size() == 1 && contracts::get<PlayerBoat>(commands.front().body).action == kind,
                    "single boat command");
            const auto receipt = h.engine->apply_command_prefix(commands);
            require((receipt.events.front().kind == TraceKind::command_applied) == accepted, "frozen verdict");
            if (accepted) {
                require(receipt.riders.size() == 1 && receipt.carts.size() == 1, "both snapshots available");
                auto wrong = receipt;
                if (kind == Ride::move) wrong.carts.begin()->second.position.x += .25;
                else wrong.riders.clear();
                bool rejected{};
                try { h.sessions.commit_prefix(commands, wrong); }
                catch (const std::logic_error&) { rejected = true; }
                require(rejected, "incomplete or inconsistent rider cannot commit");
            }
            h.sessions.commit_prefix(commands, receipt);
            h.sessions.publish(*baseline, h.out);
            h.out.flush();
        };
        board(h, number);
        commit(Ride::board);
        check_seat(h, number, true);
        h.confirm(2);
        const auto steer = [&](double x) {
            h.input(h.play("move_vehicle").f64(x).f64(1.).f64(2.5).f32(45.f).f32(0.f).boolean(false).take());
        };
        steer(-.75);
        commit(Ride::move);
        require(h.selected({h.packet("player_position"), h.packet("move_vehicle"), h.packet("set_passengers")}).empty(),
                "valid crossing does not correct the driver");
        steer(20.);
        commit(Ride::move, false);
        require(h.selected({h.packet("move_vehicle")}) == std::vector<Bytes>{h.wire.move_vehicle({-.75, 1., 2.5}, 45, 0)},
                "rejection uses the last accepted frozen position");
        leave_boat(h);
        commit(Ride::leave);
        check_seat(h, number, false);
        require(tickets.size() == 4, "one crossing replaces both tickets");
        h.engine->advance(tickets);
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(h.selected({h.packet("player_position"), h.packet("move_vehicle"), h.packet("set_passengers")}).empty(),
                "the settled tick does not replay the frozen ride");
    }
}

// A stopped server still takes what players do to a boat. A creature in it sits
// off the middle, before or behind it, and so in a column of its own.
CIRCUIT_TEST("a player boards, turns and leaves a boat with a cow in it while the server is frozen") {
    using Ride = PlayerBoat::Action;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool first : {false, true}) {
        Host h(game, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        h.selected({});
        // With the cow alone the boat waits beside the edge of a column.
        SummonEntity shell{"minecraft:oak_boat", {.5, 1., first ? .2 : 2.5}, {}};
        shell.boat.emplace().no_gravity = true;
        h.tick({shell, SpawnAnimal{.species = AnimalSpecies::cow, .position = {8.5, 1., 8.5}}});
        const auto shown = h.selected({h.packet("add_entity")});
        require(shown.size() == 2, "the boat and the cow appear");
        const auto number = protocol::open_packet(shown.front())->fields.varint().value();
        const auto world = h.engine->dump();
        const auto& bodies = world.level(level).entities;
        const auto actor = [&](gameplay::EntityKind kind) {
            const auto it = std::ranges::find(bodies, kind, &gameplay::Entity::kind);
            require(it != bodies.end(), "in the level");
            return BoundActor{it->id, it->uuid.high, it->uuid.low, level};
        };
        const auto hull = actor(gameplay::EntityKind::boat), rider = actor(gameplay::EntityKind::cow);
        const auto seat = [&] {
            StoredPlacement body{{1, 1, 1}, {1, 1, 1}, 0, false, {}, {}};
            body.return_only = true;
            body.operation = WorldOperation{RideAction{rider, hull}};
            h.tick({body});
            require(h.engine->entity(level, hull.id)->boat().ride.read().seats[first ? 0 : 1].creature == rider.id, "the cow sits");
        };
        if (!first) {
            board(h, number);
            h.tick();
            h.confirm(2);
        }
        seat();
        h.tick();
        const auto initial = h.engine->dump();
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        const auto baseline = engine_under_test()(h.bundle, 7, options, &initial);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        // The open tick shows nobody its bodies; a second world takes the same
        // orders and ends its tick.
        std::vector<Command> taken;
        const auto commit = [&](Ride kind) {
            h.sessions.process(h.network, h.out, *baseline);
            auto commands = h.queue.drain();
            std::erase_if(commands, [](const Command& c) {
                return contracts::holds_alternative<AddTicket>(c.body) || contracts::holds_alternative<RemoveTicket>(c.body);
            });
            require(commands.size() == 1 && contracts::get<PlayerBoat>(commands.front().body).action == kind, "single boat command");
            const auto receipt = h.engine->apply_command_prefix(commands);
            require(receipt.events.front().kind == TraceKind::command_applied, "accepted");
            taken.insert(taken.end(), commands.begin(), commands.end());
            const auto crossed = std::ranges::count(receipt.events, TraceKind::entity_changed_chunk, &TraceRecord::kind);
            require(crossed == (kind == Ride::leave ? 0 : 1), "only the cow comes over another column");
            h.sessions.commit_prefix(commands, receipt);
            h.sessions.publish(*baseline, h.out);
            h.out.flush();
        };
        const auto cow = [&] {
            const auto twin = engine_under_test()(h.bundle, 7, options, &initial);
            twin->advance(taken);
            return twin->entity(level, rider.id)->position.z;
        };
        if (first) {
            board(h, number);
            commit(Ride::board);
            const auto twin = engine_under_test()(h.bundle, 7, options, &initial);
            twin->advance(taken);
            require(twin->entity(level, hull.id)->boat().ride.read().seats[0].player == player, "the player drives");
            require(cow() < 0. && cow() > -.3, "the cow makes room behind the driver");
            h.confirm(2);
        } else {
            h.input(h.play("move_vehicle").f64(.5).f64(1.).f64(.2).f32(0.f).f32(0.f).boolean(false).take());
            commit(Ride::move);
            require(cow() < 0. && cow() > -.3, "the cow hangs over the edge behind the driver");
        }
        leave_boat(h);
        commit(Ride::leave);
        h.engine->advance({});
        h.sessions.publish(*h.engine, h.out);
        require(h.engine->entity(level, rider.id)->position.z == h.engine->entity(level, hull.id)->position.z,
                "alone it sits in the middle again");
    }
}

CIRCUIT_TEST("a rider sees the other level, the boat and the seat after a portal") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        const auto number = launch(h, false);
        board(h, number);
        h.tick();
        check_seat(h, number, true);
        h.confirm(2);
        const auto id = h.engine->player(player)->avatar->vehicle;
        const auto uuid = h.engine->entity(level, id)->uuid;
        h.tick({place({0, 1, 2}, registry_block("end_portal"))});
        h.selected({});
        std::vector<net::Bytes> frames;
        for (int turn = 0; turn < 4 && h.engine->player(player)->avatar->dimension == level; ++turn) {
            h.tick();
            auto sent = h.selected({h.packet("respawn"), h.packet("player_position"), h.packet("add_entity"),
                                    h.packet("set_passengers")});
            frames.insert(frames.end(), sent.begin(), sent.end());
        }
        // The boat has a new id there and keeps its UUID.
        const auto rider = *h.engine->player(player)->avatar;
        require(rider.dimension == DimensionId::the_end && rider.vehicle != id, "through the portal in the boat");
        const auto hull = h.engine->entity(DimensionId::the_end, rider.vehicle);
        require(hull && hull->uuid == uuid, "the same boat");
        require(hull->position.x == 100.5 && rider.position.y == hull->position.y - .4125, "on the platform");
        // The boat follows once its column was sent.
        for (int turn = 0; turn < 20; ++turn) {
            if (turn == 1) h.confirm(3);
            h.tick();
            auto sent = h.selected({h.packet("add_entity"), h.packet("player_position"), h.packet("set_passengers")});
            frames.insert(frames.end(), sent.begin(), sent.end());
        }
        std::vector<int> order;
        for (const auto& frame : frames) order.push_back(protocol::open_packet(frame)->id);
        require(order == std::vector<int>{h.packet("respawn"), h.packet("player_position"), h.packet("add_entity"),
                                          h.packet("set_passengers")}, "one of each, the seat last");
        const auto shown = protocol::open_packet(frames[2])->fields.varint().value();
        const std::array<std::int32_t, 1> seat{1};
        require(frames[3] == h.wire.passengers(shown, seat), "the player sits in the boat that arrived");
    }
}

// A command seats a player on any body, also on one that is no vehicle.
CIRCUIT_TEST("a command that moves a ridden body of any kind tells its angles") {
    for (auto game : {"java-1.21.4", "java-1.21.8"})
        for (const char* kind : {"zombie", "skeleton", "creeper", "cow", "cod", "endermite", "slime", "armor_stand"}) {
            Host h(game, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
            h.join();
            h.tick();
            h.tick({SummonEntity{std::string("minecraft:") + kind, {2.5, 0., 2.5}, {}}});
            const auto state = h.engine->dump();
            const auto& list = state.level(level).entities;
            require(list.size() == 1, std::format("born: {} {}", list.size(), kind));
            const auto body = list.at(0);
            const BoundActor mount{body.id, body.uuid.high, body.uuid.low, level};
            const auto order = [&](WorldOperation operation) {
                StoredPlacement job{{1, 1, 1}, {1, 1, 1}, 0, false, {}, {}};
                job.return_only = true;
                job.operation = std::move(operation);
                h.selected({});
                h.tick({job});
                return h.selected({h.packet("player_position"), h.packet("teleport_entity")});
            };
            (void)order(RideAction{{{}, player.hi, player.lo, level}, mount});
            h.confirm(2);
            h.tick();
            require(h.engine->player(player)->avatar->vehicle == body.id, std::string("seated: ") + kind);
            MoveActors move{Vec3{5.5, 0., 5.5}, {mount}};
            move.looks = {{90, 10}};
            const auto sent = order(move);
            require(sent.size() == 2 && protocol::open_packet(sent[1])->id == h.packet("teleport_entity"), std::string("told: ") + kind);
            auto place = protocol::open_packet(sent[1])->fields;
            (void)place.varint();
            for (int i = 0; i < 6; ++i) (void)place.f64();
            const auto yaw = place.f32().value(), pitch = place.f32().value();
            require(yaw == 90 && pitch == 10, std::format("{} faces {} {}", kind, yaw, pitch));
        }
}

// Recorded with seen/rare: the rider is told its seat and then the vehicle,
// before the usual update of the vehicle that everyone gets.
CIRCUIT_TEST("a command that moves a vehicle tells the player on it") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (const bool rail : {false, true}) {
        Host h(game, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        h.tick({SummonEntity{rail ? "minecraft:minecart" : "minecraft:oak_boat", {2.5, 0., 2.5}, {}}});
        const auto hull = [&] { return h.engine->dump().level(level).entities.at(0); };
        const auto body = hull();
        const BoundActor vehicle{body.id, body.uuid.high, body.uuid.low, level};
        const auto order = [&](WorldOperation operation) {
            StoredPlacement job{{1, 1, 1}, {1, 1, 1}, 0, false, {}, {}};
            job.return_only = true;
            job.operation = std::move(operation);
            h.selected({});
            h.tick({job});
            return h.selected({h.packet("player_position"), h.packet("teleport_entity")});
        };
        const auto number = [&] {
            const auto shown = h.selected({h.packet("add_entity")});
            require(shown.size() == 1, "the vehicle appears");
            return protocol::open_packet(shown.front())->fields.varint().value();
        }();
        (void)order(RideAction{{{}, player.hi, player.lo, level}, vehicle});
        h.confirm(2);
        h.tick();
        const auto rider = [&] { return *h.engine->player(player)->avatar; };
        require(rider().vehicle == body.id, "the player sits");
        for (const bool turned : {false, true}) {
            const auto before = rider();
            const auto from = hull();
            MoveActors move{Vec3{5.5, 0., turned ? 5.5 : 2.5}, {vehicle}};
            if (turned) move.looks = {{90, 10}};
            const auto sent = order(move);
            const auto after = rider();
            const auto facing = [&](const gameplay::Entity& e) { return rail ? e.minecart().yaw : e.boat().yaw; };
            require(after.vehicle == body.id && hull().position == *move.to, "both are there");
            require(!turned || (after.yaw == before.yaw + 90 - facing(from) && after.pitch == before.pitch + 10), "the player turns with the vehicle");
            require(sent.size() == 2 && protocol::open_packet(sent[0])->id == h.packet("player_position") &&
                    protocol::open_packet(sent[1])->id == h.packet("teleport_entity"), "the seat comes first");
            auto seat = protocol::open_packet(sent[0])->fields;
            const auto teleport = seat.varint().value();
            require(seat.f64().value() == after.position.x && seat.f64().value() == after.position.y && seat.f64().value() == after.position.z, "the seat");
            for (int i = 0; i < 3; ++i) require(seat.f64().value() == 0, "no speed");
            require(seat.f32().value() == (turned ? after.yaw : 0) && seat.f32().value() == (turned ? after.pitch : 0) &&
                    seat.i32().value() == (turned ? 0 : 24), "the angles of the player");
            auto place = protocol::open_packet(sent[1])->fields;
            require(place.varint().value() == number && place.f64().value() == 5.5 && place.f64().value() == 0 && place.f64().value() == move.to->z, "the vehicle");
            for (int i = 0; i < 3; ++i) require(place.f64().value() == 0, "no speed");
            const auto yaw = place.f32().value(), pitch = place.f32().value();
            const auto relative = place.i32().value();
            require(!turned || (yaw == 90 && pitch == 10 && !relative), "the new angles");
            require(turned || rail || (yaw == 0 && pitch == 0 && relative == 24), "a boat keeps the angles of its driver");
            (void)place.boolean();
            require(place.remaining() == 0, "nothing more");
            h.confirm(teleport);
            h.tick();
            require(rider().vehicle == body.id && hull().position == *move.to, "the answer of the client changes nothing");
        }
    }
}

} // namespace circuit::test::avatar
