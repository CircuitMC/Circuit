// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/gameplay/reward_loot.hpp>

namespace circuit::test::avatar {
namespace {
constexpr BlockPos support{0, 0, 2};
constexpr BlockPos track{0, 1, 2};

int read_cart_type(Host& h, int type) {
    const auto frames = h.selected({h.packet("add_entity")});
    require(frames.size() == 1, "one minecart appearance");
    auto decoded = protocol::open_packet(frames[0]).value();
    const auto id = decoded.fields.varint().value();
    (void)decoded.fields.uuid().value();
    require(decoded.fields.varint().value() == type && decoded.fields.f64().value() == .5 &&
            decoded.fields.f64().value() == 1.0625 && decoded.fields.f64().value() == 2.5,
            "version-specific cart type on the rail centerline");
    return id;
}

int read_cart(Host& h, bool hopper) {
    return read_cart_type(h, hopper ? (h.bundle.protocol == 769 ? 62 : 63) : 24);
}

void open(Host& h, int number) {
    h.input(h.play("interact").varint(number).varint(0).varint(0).boolean(false).take());
}

void menu(Host& h, bool hopper, std::optional<std::size_t> stone = {}) {
    const auto frames = h.selected({h.packet("open_screen"), h.packet("container_set_content")});
    require(frames.size() == 2, "window then complete contents");
    auto opened = protocol::open_packet(frames.front()).value();
    require(opened.id == h.packet("open_screen") && opened.fields.varint().value() == 1 &&
            opened.fields.varint().value() == (hopper ? 16 : 2), "exact cart menu");
    auto full = protocol::open_packet(frames.back()).value();
    require(full.id == h.packet("container_set_content") && full.fields.varint().value() == 1, "first menu image");
    (void)full.fields.varint().value();
    require(full.fields.varint().value() == (hopper ? 41 : 63), "all cargo and player slots");
    if (stone) {
        require(*stone < 27, "the reward is in the raft");
        for (std::size_t i = 0; i < 27; ++i) {
            if (i != *stone) require(full.fields.varint().value() == 0, "empty cargo slot");
            else require(full.fields.varint().value() == 1 && full.fields.varint().value() == h.item(items::stone) &&
                         full.fields.varint().value() == 0 && full.fields.varint().value() == 0,
                         "the first menu shows one plain stone in the generated slot");
        }
    }
}

CIRCUIT_TEST("frozen minecart placement, interaction, transfer and close publish once with independent cart images") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool hopper : {false, true}) {
        Host h(game, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        h.tick({place(support, blocks::stone()), place(track, blocks::rail()),
                SetPlayerSlot{player, hotbar_first, {hopper ? items::hopper_minecart : items::chest_minecart, 1}},
                SetPlayerSlot{player, hotbar_first + 1, {items::stone, 9}}});
        h.tick();
        h.selected({});
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        const auto initial = h.engine->dump();
        const auto baseline = engine_under_test()(h.bundle, 7, options, &initial);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        const auto publish = [&] { h.sessions.publish(*baseline, h.out); h.out.flush(); };
        EntityId cart{};
        const auto commit = [&](int step) {
            h.sessions.process(h.network, h.out, *baseline);
            const auto commands = h.queue.drain();
            require(commands.size() == 1, "one mobile command");
            const auto& body = commands.front().body;
            if (!step) require(contracts::get<PlayerUse>(body).cart_only, "placement carries the rail intent");
            if (step == 1) require(contracts::get<PlayerCart>(body).target == cart, "opens by simulation id");
            if (step == 2) require(contracts::get<ContainerClick>(body).cart == cart, "clicks by simulation id");
            if (step == 3) require(contracts::get<CloseContainer>(body).cart == cart, "closes without a fixed container");
            const auto receipt = h.engine->apply_command_prefix(commands);
            require(receipt.events.front().kind == TraceKind::command_applied, "mobile action accepted");
            if (!step) {
                require(receipt.cart_births.size() == 1, "placement snapshot");
                cart = receipt.cart_births.front().id;
            }
            auto wrong = receipt;
            if (!step) wrong.cart_births.front().position.y += .5;
            if (step == 1) wrong.carts.clear();
            if (step == 2) {
                auto& load = wrong.carts.at({level, cart}).minecart().load;
                auto old = *load;
                require(old.slots.front() == ItemStack{items::stone, 9}, "player stack entered cart");
                old.slots.front() = {};
                load = CartRecord(std::move(old));
            }
            if (step == 3) wrong.cart_births.emplace_back(EntityKind::minecart);
            bool bad{};
            try { h.sessions.commit_prefix(commands, wrong); }
            catch (const std::logic_error&) { bad = true; }
            require(bad, "a malformed cart image must not commit a partial prefix");
            h.sessions.commit_prefix(commands, receipt);
            publish();
        };
        h.input(h.play("use_item_on").varint(0).position({track.x, track.y, track.z}).varint(1)
            .f32(.5f).f32(.125f).f32(.5f).boolean(false).boolean(false).varint(1).take());
        commit(0);
        const auto number = read_cart(h, hopper);
        open(h, number);
        commit(1);
        menu(h, hopper);
        h.input(h.play("container_click").varint(1).varint(0).i16(hopper ? 33 : 55).i8(0)
                    .varint(1).varint(0).u8(0).take());
        commit(2);
        require(!h.selected({h.packet("container_set_content"), h.packet("container_set_slot")}).empty(),
                "reconcile a stale client state");
        h.input(h.play("container_close").varint(1).take());
        commit(3);
        h.selected({});
        const auto quiet = [&] {
            require(h.selected({h.packet("add_entity"), h.packet("open_screen"), h.packet("container_close"),
                                h.packet("remove_entities")}).empty(), "no duplicate birth or menu");
        };
        publish();
        quiet();
        h.engine->advance({});
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        quiet();
        require(h.engine->entity(level, cart)->minecart().load->slots.front() == ItemStack{items::stone, 9} &&
                h.engine->player(player)->slots[hotbar_first + 1].empty(), "one debit and one deposit");
    }
}

struct RaftReward final : RewardTable {
    const std::string& sequence() const noexcept override { static const std::string name{"lab:raft"}; return name; }
    SequenceIdHash sequence_hash() const noexcept override { return {}; }
    std::optional<std::vector<ItemStack>> roll(const GameData&, RewardRandom&, const RewardContext&) const override {
        return std::vector<ItemStack>{{items::stone, 1}};
    }
};

CIRCUIT_TEST("opening a sealed chest raft while frozen publishes its generated cargo once") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto rules = std::make_shared<GameData>();
        rules->reward_tables["lab:raft"] = std::make_shared<RaftReward>();
        auto data = std::make_shared<server::ServerData>();
        data->game = rules;
        data->registries = *server::synced_registries(BundleRegistry::select_for_replay(game, portal_rules).value()->protocol);
        Host h(game, portal_rules, nullptr, 0, false, data, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        h.selected({});
        SummonEntity raft{"minecraft:bamboo_chest_raft", {.5, 1., 2.5}, {}};
        auto& hull = raft.boat.emplace();
        hull.no_gravity = true;
        hull.slots.resize(27);
        hull.loot = VehicleLoot{"lab:raft", -3571};
        h.tick({raft});
        const auto frames = h.selected({h.packet("add_entity")});
        require(frames.size() == 1, "one chest raft");
        const auto number = protocol::open_packet(frames.front())->fields.varint().value();
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        options.data = rules;
        const auto initial = h.engine->dump();
        const auto baseline = restore_engine(h.bundle, 7, initial, options);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        h.input(h.play("interact").varint(number).varint(0).varint(0).boolean(true).take());
        h.sessions.process(h.network, h.out, *baseline);
        const auto commands = h.queue.drain();
        require(commands.size() == 1 && contracts::get<PlayerBoat>(commands.front().body).action ==
                PlayerBoat::Action::open, "sneaking opens the raft");
        const auto id = contracts::get<PlayerBoat>(commands.front().body).target;
        const auto receipt = h.engine->apply_command_prefix(commands);
        require(receipt == oracle::oracle_engine_factory()(h.bundle, 7, options, &initial)->apply_command_prefix(commands),
                "both engines reveal the same cargo");
        require(receipt.events.size() == 2 && receipt.events.back().kind == TraceKind::boat_slot_changed,
                "one newly filled slot");
        auto wrong = receipt;
        wrong.events.back().kind = TraceKind::cart_slot_changed;
        bool refused{};
        try { h.sessions.commit_prefix(commands, wrong); }
        catch (const std::logic_error&) { refused = true; }
        require(refused, "a minecart slot cannot fill a boat");
        h.sessions.commit_prefix(commands, receipt);
        h.sessions.publish(*baseline, h.out);
        h.out.flush();
        menu(h, false, receipt.events.back().b >> 48);
        h.engine->advance({});
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        const auto load = h.engine->entity(level, id)->boat().load;
        require(!load->loot && std::ranges::count(load->slots, ItemStack{items::stone, 1}) == 1 &&
                h.selected({h.packet("open_screen")}).empty(), "settlement preserves the cargo and window");
    }
}

CIRCUIT_TEST("a live chest minecart loses its window when the entity disappears") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        h.selected({});
        SummonEntity cart{"minecraft:chest_minecart", {.5, 1.0625, 2.5}, {}};
        cart.cart.emplace().slots.resize(27);
        h.tick({place(support, blocks::stone()), place(track, blocks::rail()), cart});
        const auto number = read_cart(h, false);
        open(h, number);
        h.tick();
        menu(h, false);
        const auto born = h.engine->dump().overworld().entities.front().id;
        h.tick({RemoveEntity{born}});
        require(h.selected({h.packet("container_close")}).size() == 1, "the dead cart has no addressable menu");
    }
}

CIRCUIT_TEST("breaking a frozen minecart releases its player or creature across a column edge") {
    constexpr PlayerKey guest{7, 11};
    enum class Seat { player, cow, crossing };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto seat : {Seat::player, Seat::cow, Seat::crossing}) {
        Host h(game, portal_rules, nullptr, 1, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        h.selected({});
        const bool person = seat == Seat::player;
        const bool crossing = seat == Seat::crossing;
        SummonEntity cart{"minecraft:minecart", {2.5, 0., crossing ? .5 : 2.5}, {}};
        if (person) h.tick({cart, PlayerPresence{guest, {3.5, 0., 2.5}}});
        else h.tick({cart, SpawnAnimal{.species = AnimalSpecies::cow, .position = {8.5, 0., 8.5}}});
        const auto shown = h.selected({h.packet("add_entity")});
        require(!shown.empty(), "the cart appears first");
        const auto number = protocol::open_packet(shown.front())->fields.varint().value();
        const auto world = h.engine->dump();
        const auto actor = [&](EntityKind kind) {
            const auto& bodies = world.overworld().entities;
            const auto it = std::ranges::find(bodies, kind, &Entity::kind);
            require(it != bodies.end(), "present in the level");
            return BoundActor{it->id, it->uuid.high, it->uuid.low, level};
        };
        const auto hull = actor(EntityKind::minecart);
        const auto rider = person ? BoundActor{{}, guest.hi, guest.lo, level} : actor(EntityKind::cow);
        StoredPlacement board{{1, 1, 1}, {1, 1, 1}, 0, false, {}, {}};
        board.return_only = true;
        board.operation = WorldOperation{RideAction{rider, hull}};
        h.tick({board});
        require(h.engine->entity(level, hull.id)->minecart().ride.read().seats[0].occupied(), "one passenger");
        h.selected({});
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        const auto initial = h.engine->dump();
        const auto baseline = restore_engine(h.bundle, 7, initial, options);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        h.input(h.play("interact").varint(number).varint(1).boolean(false).take());
        h.sessions.process(h.network, h.out, *baseline);
        const auto commands = h.queue.drain();
        require(commands.size() == 1 && contracts::get<PlayerCart>(commands.front().body).attack, "creative hit");
        const auto receipt = h.engine->apply_command_prefix(commands);
        require(receipt == oracle::oracle_engine_factory()(h.bundle, 7, options, &initial)->apply_command_prefix(commands),
                "same release and passenger on both engines");
        const auto release = person ? TraceKind::boat_leave : TraceKind::boat_release;
        require(std::ranges::count(receipt.events, release, &TraceRecord::kind) == 1 &&
                std::ranges::count(receipt.events, TraceKind::entity_changed_chunk, &TraceRecord::kind) == crossing,
                "only the creature at the edge changes columns");
        auto wrong = receipt;
        const auto event = crossing ? TraceKind::entity_changed_chunk : release;
        ++std::ranges::find(wrong.events, event, &TraceRecord::kind)->a;
        bool refused{};
        try { h.sessions.commit_prefix(commands, wrong); }
        catch (const std::logic_error&) { refused = true; }
        require(refused, "the release must match the cart and the crossing passenger");
        h.sessions.commit_prefix(commands, receipt);
        h.sessions.publish(*baseline, h.out);
        h.out.flush();
        require(h.selected({h.packet("remove_entities")}).size() == 1, "one removal while frozen");
        h.engine->advance({});
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(!h.engine->entity(level, hull.id) && h.selected({h.packet("remove_entities")}).empty(),
                "the cart stays gone");
        if (person) require(!h.engine->player(guest)->avatar->vehicle.value, "the player is free");
        else require(h.engine->entity(level, rider.id).has_value(), "the cow stays in the world");
    }
}

CIRCUIT_TEST("frozen device cart placement reports the correct kind and delays fuel and fuse feedback until motion") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (const bool furnace : {false, true}) {
        Host h(game, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        const auto kind = furnace ? blocks::RailKind::rail : blocks::RailKind::activator;
        h.tick({place(support, blocks::stone()), place(track, blocks::rail(kind)),
                place({1, 1, 2}, blocks::redstone_block()),
                SetPlayerSlot{player, hotbar_first, {furnace ? items::furnace_minecart : items::tnt_minecart, 1}},
                SetPlayerSlot{player, offhand_slot, {items::charcoal, 2}}});
        h.tick();
        h.selected({});
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        const auto start = h.engine->dump();
        const auto baseline = engine_under_test()(h.bundle, 7, options, &start);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        const auto publish = [&] { h.sessions.publish(*baseline, h.out); h.out.flush(); };
        h.input(h.play("use_item_on").varint(0).position({track.x, track.y, track.z}).varint(1)
            .f32(.5f).f32(.125f).f32(.5f).boolean(false).boolean(false).varint(1).take());
        h.sessions.process(h.network, h.out, *baseline);
        const auto place_cart = h.queue.drain();
        const auto item = furnace ? CartItem::furnace : CartItem::tnt;
        require(place_cart.size() == 1 && contracts::get<PlayerUse>(place_cart.front().body).cart_item == item,
                "only the corresponding rail intent");
        const auto birth = h.engine->apply_command_prefix(place_cart);
        require(birth.cart_births.size() == 1, "an immutable cold appearance");
        const auto id = birth.cart_births.front().id;
        auto forged = birth;
        auto& load = forged.cart_births.front().minecart().load;
        auto changed = *load;
        if (furnace) std::get<FurnaceCart>(changed.device).fuel = 1;
        else std::get<ExplosiveCart>(changed.device).fuse = 1;
        load = CartRecord(std::move(changed));
        bool refused = false;
        try { h.sessions.commit_prefix(place_cart, forged); }
        catch (const std::logic_error&) { refused = true; }
        require(refused, "furnace fuel and fuse cannot be forged at birth");
        h.sessions.commit_prefix(place_cart, birth);
        publish();
        const auto number = read_cart_type(h, furnace ? 54 : h.bundle.protocol == 769 ? 126 : 128);
        if (furnace) {
            h.input(h.play("interact").varint(number).varint(0).varint(1).boolean(false).take());
            h.sessions.process(h.network, h.out, *baseline);
            const auto stoke = h.queue.drain();
            require(stoke.size() == 1 && contracts::get<PlayerCart>(stoke.front().body) ==
                    PlayerCart{player, id, 1, false, 0, true}, "offhand stoke without an inventory window");
            const auto result = h.engine->apply_command_prefix(stoke);
            require(result.slots.size() == 1 && result.slots[0].value == ItemStack{items::charcoal, 1},
                    "only one charcoal spent");
            h.sessions.commit_prefix(stoke, result);
        }
        publish();
        require(h.selected({h.packet("add_entity"), h.packet("open_screen"), h.packet("entity_event")}).empty(),
                "frozen prefix is visible once and never lights its own fuse");
        h.engine->advance({});
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        const auto expected = furnace ? protocol::Writer{}.varint(h.packet("set_entity_data")).varint(number)
            .u8(h.bundle.protocol == 769 ? 14 : 13).varint(8).boolean(true).u8(255).take()
            : h.wire.entity_event(number, 10);
        const auto frames = h.selected({h.packet("set_entity_data"), h.packet("entity_event"), h.packet("add_entity")});
        require(std::ranges::count(frames, expected) == 1, "exact hot flag or prime status on first motion");
        h.engine->advance({});
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        const auto next = h.selected({h.packet("set_entity_data"), h.packet("entity_event"), h.packet("add_entity")});
        require(std::ranges::count(next, expected) == 0, "the same transition is not rebroadcast");
    }
}
} // namespace
} // namespace circuit::test::avatar
