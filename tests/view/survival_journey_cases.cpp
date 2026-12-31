// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../oracle/oracle_engine.hpp"
#include <circuit/gameplay/spawner.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>
#include <array>
#include <map>

namespace circuit::test::avatar {
namespace {
constexpr BlockPos bench{1, 0, 2};

// Each stop has an independent save. Only this preparation describes the
// site and supplies. The player has no commands or creative inventory.
struct Camp {
    PlayerInventory inventory{};
    std::vector<CommandBody> site;

    Camp(std::initializer_list<ItemStack> hotbar) {
        inventory.player = player;
        auto& body = inventory.avatar.emplace();
        body.position = spawn;
        body.game_mode = 0;
        body.on_ground = true;
        std::ranges::copy(hotbar, inventory.slots.begin() + hotbar_first);
        for (int x = -4; x <= 5; ++x)
            for (int z = -4; z <= 8; ++z) site.push_back(place({x, -1, z}, blocks::stone()));
    }
    void block(BlockPos p, BlockState state) { site.push_back(place(p, state)); }
    void table() { block(bench, registry_block("crafting_table")); }
};

// Leave the rest of the world empty. In particular the oracle need not
// copy a floor in every column of the camera on every turn of a furnace.
auto make_engine(const VersionBundle& bundle, const server::ServerData& data, const WorldDump& state, bool reference) {
    runtime::EngineOptions options;
    options.data = data.game;
    auto make = reference ? oracle::oracle_engine_factory() : runtime::strict_engine_factory();
    return make(bundle, 7, options, &state);
}

Bytes image(const VersionBundle& bundle, const WorldDump& state) {
    return storage::encode_checkpoint({std::string(bundle.id), std::string(portal_rules), 7, state, {}});
}

WorldDump recover(const VersionBundle& bundle, const WorldDump& state) {
    const auto bytes = image(bundle, state);
    auto saved = storage::decode_checkpoint(bytes, {.expected_entity_namespace = ns});
    require(saved.has_value(), saved ? "" : saved.error());
    require(saved->state == state && image(bundle, saved->state) == bytes, "the checkpoint round trip is exact");
    return std::move(saved->state);
}

WorldDump prepare(const VersionBundle& bundle, const server::ServerData& data, Camp camp) {
    WorldDump state{};
    state.entity_namespace = ns;
    state.next_entity_id = 1;
    state.players.push_back(std::move(camp.inventory));
    auto world = make_engine(bundle, data, state, false);
    Admissions input;
    world->advance(input({ticket(1, {}, 1), SetDifficulty{2}, SetGameRule{"randomTickSpeed", 0}}));
    world->advance(input(std::move(camp.site)));
    return recover(bundle, world->dump());
}

struct Journey : Host {
    std::unique_ptr<runtime::Engine> reference;
    int window{}, sequence{};

    Journey(const char* version, const std::shared_ptr<const server::ServerData>& data, const WorldDump& saved)
        : Host(version, portal_rules, &saved, 0, false, data, false, 2, false,
               [&](const auto& bundle, auto, const auto&, const auto* state) { return make_engine(bundle, *data, *state, false); }),
          reference(make_engine(bundle, *data, saved, true)) {
        require(engine->dump() == saved && reference->dump() == saved, "both engines resume the same save");
        join();
        turns(2);
        require(!body().game_mode && !body().living.dead, "joined in survival");
    }

    PlayerInventory inventory() const { return engine->player(player).value(); }
    PlayerAvatar body() const { return inventory().avatar.value(); }
    BlockState block(BlockPos p) const { return engine->block(body().dimension, p).value(); }
    int count(std::uint16_t kind) const {
        int n{};
        const auto inv = inventory();
        for (int i = 9; i <= 44; ++i) if (inv.slots[i].item == kind) n += inv.slots[i].count;
        return n;
    }

    void turns(int n = 1) {
        while (n-- > 0) {
            sessions.process(network, out, *engine);
            sessions.prepare_tick(*engine);
            const auto commands = queue.drain();
            engine->advance(commands);
            reference->advance(commands);
            require(engine->trace() == reference->trace() && engine->changes() == reference->changes() &&
                    engine->events() == reference->events() && engine->dump() == reference->dump(),
                    std::format("{} differs from the oracle at tick {}", bundle.id, engine->time()));
            sessions.publish(*engine, out);
            out.flush();
            require(!network.delivered(id).kicked, "the player stays connected");
            for (const auto& frame : selected(id, replies, {packet("keep_alive")}))
                input(play("keep_alive").i64(protocol::open_packet(frame)->fields.i64().value()).take());
        }
    }
    std::size_t replies{};

    std::vector<Bytes> frames(std::string_view name) { return selected({packet(name)}); }
    void drain() { selected({}); }
    void send(Bytes bytes) {
        input(std::move(bytes));
        turns();
    }
    void select(int hotbar) {
        send(play("set_carried_item").i16(hotbar).take());
        require(body().held == hotbar, "selected hotbar slot");
    }
    void hold(std::uint16_t kind) {
        const auto inv = inventory();
        const auto i = std::ranges::find(inv.slots, kind, &ItemStack::item) - inv.slots.begin();
        require(i >= hotbar_first && i < offhand_slot, items::info(kind)->name);
        select(static_cast<int>(i - hotbar_first));
    }
    void expect_slot(int index, ItemStack expected) {
        const auto messages = frames("container_set_slot");
        const auto stack = expected.empty() ? server::WireStack{} :
            server::WireStack{item(expected.item), expected.count, expected.damage, expected.components};
        require(std::ranges::any_of(messages, [&](const auto& frame) {
            auto fields = protocol::open_packet(frame)->fields;
            if (fields.varint() != window) return false;
            return frame == wire.container_slot(window, fields.varint().value(), index, stack);
        }), std::format("client sees slot {} in window {}", index, window));
    }
    void use(float yaw = 0, float pitch = 0, int hand = 0) {
        send(play("use_item").varint(hand).varint(++sequence).f32(yaw).f32(pitch).take());
    }
    void on(BlockPos p, float height = 1.f) {
        send(play("use_item_on").varint(0).position({p.x, p.y, p.z}).varint(1).f32(.5f).f32(height).f32(.5f)
             .boolean(false).boolean(false).varint(++sequence).take());
    }
    void move(Vec3 to, bool ground = true) {
        send(play("move_player_pos").f64(to.x).f64(to.y).f64(to.z).u8(ground).take());
        require(body().position == to, "accepted movement");
    }
    void dig(BlockPos p, int ticks) {
        const auto action = [&](int status) {
            send(play("player_action").varint(status).position({p.x, p.y, p.z}).i8(1).varint(++sequence).take());
        };
        action(0);
        if (ticks) {
            turns(ticks);
            action(2);
        }
        require(block(p).is_air(), "harvested the block");
    }
    void interact(int number) {
        send(play("interact").varint(number).varint(0).varint(0).boolean(false).take());
    }
    std::vector<int> seen(std::string_view kind) {
        const auto type = protocol::ContentTables::for_protocol(bundle.protocol)->entity_type(kind).value();
        std::vector<int> numbers;
        for (const auto& frame : frames("add_entity")) {
            auto fields = protocol::open_packet(frame)->fields;
            const int number = fields.varint().value();
            (void)fields.uuid().value();
            if (fields.varint() == type) numbers.push_back(number);
        }
        return numbers;
    }
    void opened() {
        const auto menus = frames("open_screen");
        require(menus.size() == 1, "one window opened");
        window = protocol::open_packet(menus[0])->fields.varint().value();
    }
    void open(BlockPos at = bench) {
        drain();
        on(at);
        opened();
    }
    void close() {
        send(play("container_close").varint(window).take());
        window = 0;
    }
    void click(int slot, int button = 0, int mode = 0) {
        send(play("container_click").varint(window).varint(0).i16(slot).i8(button).varint(mode).varint(0).u8(0).take());
    }
    void shift(int slot) { click(slot, 0, 1); }
    void fill(std::uint16_t kind, std::initializer_list<int> cells) {
        const auto inv = inventory();
        const auto from = std::ranges::find(inv.slots, kind, &ItemStack::item);
        require(from >= inv.slots.begin() + 9 && from < inv.slots.begin() + 45, items::info(kind)->name);
        const int slot = static_cast<int>(from - inv.slots.begin()) + table_slots - 9;
        click(slot);
        for (int cell : cells) click(cell, 1);
        if (!inventory().cursor.empty()) click(slot);
    }
    void craft(std::uint16_t kind) {
        require(inventory().table[0].item == kind, items::info(kind)->name);
        shift(0);
        require(count(kind) > 0, "took crafting output");
    }

    // Login, equipping armor and changing a bucket all send the whole menu.
    void check_bag() {
        const auto stack = [&](const ItemStack& s) {
            return s.empty() ? server::WireStack{} : server::WireStack{item(s.item), s.count, s.damage, s.components};
        };
        const auto inv = inventory();
        std::vector<server::WireStack> slots;
        for (const auto& s : inv.slots) slots.push_back(stack(s));
        const auto contents = frames("container_set_content");
        require(std::ranges::any_of(contents, [&](const auto& frame) {
            auto fields = protocol::open_packet(frame)->fields;
            if (fields.varint() != 0) return false;
            return frame == wire.container_content(0, fields.varint().value(), slots, stack(inv.cursor));
        }), "the client sees the complete inventory, wear and components");
    }
};

void journey(const Camp& camp, const std::function<void(Journey&)>& play) {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto* jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        static std::map<std::string, std::shared_ptr<const server::ServerData>> packs;
        auto& data = packs[version];
        if (!data) data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        auto saved = prepare(bundle, *data, camp);
        {
            Journey h(version, data, saved);
            play(h);
            h.network.leave(h.id);
            h.turns();
            const auto state = h.engine->dump();
            require(image(bundle, state) == image(bundle, h.reference->dump()), "identical checkpoint bytes");
            saved = recover(bundle, state);
        }
        Journey again(version, data, saved);
        const auto before = std::ranges::find(saved.players, player, &PlayerInventory::player);
        const auto after = again.inventory();
        require(before != saved.players.end() && before->avatar && after.slots == before->slots &&
                after.xp_level == before->xp_level && after.avatar->dimension == before->avatar->dimension &&
                after.avatar->position == before->avatar->position && after.avatar->respawn == before->avatar->respawn &&
                after.avatar->last_death == before->avatar->last_death, "the same player, place and belongings after login");
        again.check_bag();
    }
}

CIRCUIT_TEST("survival journey: a stone pickaxe and the first iron ore") {
    Camp camp{{items::cobblestone, 3}, {items::stick, 2}};
    camp.table();
    const BlockPos ore{0, 0, 1};
    camp.block(ore, registry_block("iron_ore"));
    journey(camp, [&](Journey& h) {
        h.open();
        h.fill(items::cobblestone, {1, 2, 3});
        h.fill(items::stick, {5, 8});
        h.craft(items::stone_pickaxe);
        h.close();
        h.hold(items::stone_pickaxe);
        h.drain();
        h.dig(ore, 30);
        h.move({.5, 0, 1.5});
        h.turns(20);
        require(h.count(items::raw_iron) == 1 && h.inventory().slots[36 + h.body().held].damage == 1,
                "the stone pick harvested one raw iron");
        require(h.frames("take_item_entity").size() == 1, "one pickup reached the player");
    });
}

CIRCUIT_TEST("survival journey: fuel a furnace and craft an iron pickaxe") {
    Camp camp{{items::cobblestone, 8}, {items::raw_iron, 3}, {items::coal, 1}, {items::stick, 2}};
    camp.table();
    journey(camp, [](Journey& h) {
        h.open();
        h.fill(items::cobblestone, {1, 2, 3, 4, 6, 7, 8, 9});
        h.craft(items::furnace);
        h.close();
        h.hold(items::furnace);
        const BlockPos oven{-1, 0, 2};
        h.on(oven.relative(Direction::down));
        h.open(oven);
        h.shift(31);
        h.shift(32);
        const auto furnace = [&] { return h.engine->block_entity(level, oven).value().value(); };
        const auto burning = furnace();
        require(burning.lit_time > 0 && burning.slots[1].empty() && burning.cook_time > 0, "coal started the furnace");
        const auto bars = h.frames("container_set_data");
        require(std::ranges::contains(bars, h.wire.container_data(h.window, 0, burning.lit_time)) &&
                std::ranges::contains(bars, h.wire.container_data(h.window, 2, burning.cook_time)), "burn and progress bars");
        h.turns(600);
        require(furnace().slots[0].empty() && furnace().slots[2] == ItemStack{items::iron_ingot, 3}, "all the ore cooked");
        h.expect_slot(2, {items::iron_ingot, 3});
        h.shift(2);
        h.close();
        h.open();
        h.fill(items::iron_ingot, {1, 2, 3});
        h.fill(items::stick, {5, 8});
        h.craft(items::iron_pickaxe);
        h.close();
        require(!h.count(items::iron_ingot) && !h.count(items::stick), "the pick used all the materials");
    });
}

CIRCUIT_TEST("survival journey: craft and equip a full suit of iron armor") {
    Camp camp{{items::iron_ingot, 24}};
    camp.table();
    journey(camp, [](Journey& h) {
        h.open();
        const auto make = [&](std::uint16_t kind, std::initializer_list<int> pattern) {
            h.fill(items::iron_ingot, pattern);
            h.craft(kind);
        };
        make(items::iron_helmet, {1, 2, 3, 4, 6});
        make(items::iron_chestplate, {1, 3, 4, 5, 6, 7, 8, 9});
        make(items::iron_leggings, {1, 2, 3, 4, 6, 7, 9});
        make(items::iron_boots, {4, 6, 7, 9});
        h.close();
        require(!h.count(items::iron_ingot), "the whole suit cost 24 ingots");
        int slot = 5;
        for (auto kind : {items::iron_helmet, items::iron_chestplate, items::iron_leggings, items::iron_boots}) {
            h.hold(kind);
            h.drain();
            h.use();
            require(h.inventory().slots[slot++] == ItemStack{kind, 1} && !h.count(kind), "equipped one piece");
            h.check_bag();
        }
    });
}

CIRCUIT_TEST("survival journey: craft a shield and guard with the off hand") {
    Camp camp{{items::oak_planks, 6}, {items::iron_ingot, 1}};
    camp.table();
    journey(camp, [](Journey& h) {
        h.open();
        h.fill(items::oak_planks, {1, 3, 4, 5, 6, 8});
        h.fill(items::iron_ingot, {2});
        h.craft(items::shield);
        h.close();
        h.hold(items::shield);
        h.send(h.play("player_action").varint(6).position({0, 0, 0}).i8(0).varint(++h.sequence).take());
        require(h.inventory().slots[offhand_slot].item == items::shield, "swapped hands");
        // Another survival client approaches from the front, empty handed.
        const auto peer = h.network.connect(h.bundle.protocol);
        const auto other = peer->id();
        h.network.admit({peer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(other, h.play("accept_teleportation").varint(1).take());
        h.turns();
        h.network.receive(other, h.play("move_player_pos_rot").f64(.5).f64(0).f64(2.5).f32(180).f32(0).u8(1).take());
        h.turns(20);
        std::size_t read{};
        const auto targets = h.selected(other, read, {h.packet("add_entity")});
        require(targets.size() == 1, "the attacker sees the defender");
        const auto target = protocol::open_packet(targets[0])->fields.varint().value();
        h.drain();
        h.use(0, 0, 1);
        h.turns(5);
        server::Wire::PlayerData flags{};
        flags.living = 3;
        require(std::ranges::contains(h.frames("set_entity_data"), h.wire.player_data(1, flags)), "raised offhand shield");
        h.network.receive(other, h.play("interact").varint(target).varint(1).boolean(false).take());
        h.turns();
        require(h.body().living.health == 20 && !h.network.delivered(other).kicked, "the guard stopped the blow");
        if (h.bundle.protocol == 769)
            require(std::ranges::contains(h.frames("entity_event"), h.wire.entity_event(1, 29)), "shield status");
        else
            require(std::ranges::any_of(h.frames("sound"), [](const auto& frame) {
                return protocol::open_packet(frame)->fields.varint() == 1299;
            }), "shield sound");
        h.network.leave(other);
        h.send(h.play("player_action").varint(5).position({0, 0, 0}).i8(0).varint(++h.sequence).take());
        flags.living = 2;
        require(std::ranges::contains(h.frames("set_entity_data"), h.wire.player_data(1, flags)), "lowered shield");
    });
}

CIRCUIT_TEST("survival journey: scoop and pour both water and lava") {
    Camp camp{{items::bucket, 1}};
    camp.block({0, 1, 2}, blocks::water_source());
    camp.block({0, 1, -2}, lava_source());
    for (int z : {-2, 2}) {
        camp.block({0, 0, z}, blocks::stone());
        camp.block({0, 1, z < 0 ? -3 : 3}, blocks::stone());
    }
    journey(camp, [](Journey& h) {
        for (const int z : {2, -2}) {
            const BlockPos p{0, 1, z};
            const auto source = z > 0 ? blocks::water_source() : lava_source();
            const auto filled = z > 0 ? items::water_bucket : items::lava_bucket;
            const float yaw = z > 0 ? 0.f : 180.f;
            h.drain();
            h.use(yaw);
            require(h.block(p).is_air() && h.inventory().slots[36].item == filled, "scooped the source");
            h.check_bag();
            h.use(yaw);
            require(h.block(p) == source && h.inventory().slots[36].item == items::bucket, "restored the source");
            h.check_bag();
        }
    });
}

CIRCUIT_TEST("survival journey: sleep until morning and keep the bed as home") {
    Camp camp{};
    const BlockPos foot{1, 0, 1}, pillow{1, 0, 2};
    camp.site.push_back(SetDayTime{18000});
    camp.block(foot, registry_block("red_bed", {{"facing", "south"}, {"part", "foot"}}));
    camp.block(pillow, registry_block("red_bed", {{"facing", "south"}, {"part", "head"}}));
    journey(camp, [&](Journey& h) {
        h.drain();
        h.on(foot, .5625f);
        require(h.body().sleeping_at == pillow && h.body().respawn && h.body().respawn->position == pillow, "bound to the pillow");
        require(h.frames("player_position") == std::vector<Bytes>{h.wire.player_position(2, {1.5, .6875, 2.5}, 0, 0)},
                "the camera moved onto the bed");
        h.confirm(2);
        h.turns(105);
        const auto time = h.engine->globals().day_time;
        const auto a = h.body();
        require(!a.sleeping_at && a.respawn && a.respawn->position == pillow && time >= 24000 && time < 24100,
                "woke on the next day");
        require(h.frames("player_position") == std::vector<Bytes>{h.wire.player_position(3, a.position, a.yaw, a.pitch)},
                "the camera returned to the waking player");
        h.confirm(3);
        h.turns();
    });
}

CIRCUIT_TEST("survival journey: till, plant, grow and harvest wheat for bread") {
    Camp camp{{items::stone_hoe, 1}, {items::wheat_seeds, 3}, {items::bone_meal, 12}};
    camp.table();
    for (int x = -1; x <= 1; ++x) camp.block({x, -1, 1}, registry_block("dirt"));
    journey(camp, [](Journey& h) {
        for (int x = -1; x <= 1; ++x) {
            const BlockPos soil{x, -1, 1}, plant{x, 0, 1};
            h.select(0);
            h.on(soil);
            h.select(1);
            h.on(soil, .9375f);
            require(h.block(plant) == blocks::wheat(), "seeds became wheat");
            h.select(2);
            for (int i = 0; i < 4 && h.block(plant) != blocks::wheat(7); ++i) h.on(plant);
            require(h.block(plant) == blocks::wheat(7), "ripe wheat");
            h.dig(plant, 0);
        }
        h.turns(20);
        for (double x : {-.5, .5, 1.5}) h.move({x, 0, 1.5});
        h.turns(2);
        require(h.count(items::wheat) == 3 && !h.frames("take_item_entity").empty(),
                std::format("picked up {} of the three wheat", h.count(items::wheat)));
        h.open();
        h.fill(items::wheat, {1, 2, 3});
        h.craft(items::bread);
        h.close();
        require(h.count(items::bread) == 1 && !h.count(items::wheat), "one loaf");
    });
}

CIRCUIT_TEST("survival journey: breed two cows with wheat") {
    Camp camp{{items::wheat, 2}};
    for (double x : {-.5, 1.5})
        camp.site.push_back(SpawnAnimal{.species = AnimalSpecies::cow, .position = {x, 0., 2.5}, .mobile_cow = true});
    journey(camp, [](Journey& h) {
        const auto parents = h.seen("minecraft:cow");
        require(parents.size() == 2, "two adult cows in sight");
        for (const int number : parents) h.interact(number);
        require(!h.count(items::wheat), "both parents fed");
        h.turns(70);
        const auto calf = h.seen("minecraft:cow");
        const auto world = h.engine->dump();
        require(calf.size() == 1 && !std::ranges::contains(parents, calf.front()) &&
                std::ranges::count_if(world.overworld().entities, [](const auto& animal) {
                    return animal.kind == EntityKind::cow && animal.animal().timers.age < 0;
                }) == 1, "one newborn, with a new tracking number");
    });
}

CIRCUIT_TEST("survival journey: cast into a pond and reel at the bite") {
    Camp camp{{items::fishing_rod, 1}};
    for (int x = -2; x <= 2; ++x) for (int z = 1; z <= 7; ++z)
        for (int y = -2; y <= -1; ++y) camp.block({x, y, z}, blocks::water_source());
    journey(camp, [](Journey& h) {
        h.drain();
        h.use(0, 25);
        const auto hooks = h.seen("minecraft:fishing_bobber");
        require(hooks.size() == 1, "one bobber");
        const auto bite = h.wire.fishing_metadata(hooks[0], std::nullopt, true);
        bool ready{};
        for (int i = 0; i < 800 && !ready; ++i) {
            h.turns();
            ready = std::ranges::contains(h.frames("set_entity_data"), bite);
        }
        require(ready, "the bobber signalled a bite");
        h.use(0, 25);
        require(h.seen("minecraft:item").size() == 1 && h.inventory().slots[36].damage == 1, "reeled in a catch");
        h.turns(40);
        require(!h.frames("take_item_entity").empty() && std::ranges::any_of(h.inventory().slots, [](const auto& stack) {
            return !stack.empty() && stack.item != items::fishing_rod;
        }), "the player received the catch");
    });
}

CIRCUIT_TEST("survival journey: find and mine a monster spawner in a cave") {
    Camp camp{{items::iron_pickaxe, 1}};
    const BlockPos cage{0, 0, 3};
    for (int x = -4; x <= 4; ++x) for (int z = -2; z <= 7; ++z) {
        camp.block({x, 3, z}, blocks::stone());
        if (x == -4 || x == 4 || z == -2 || z == 7)
            for (int y = 0; y < 3; ++y) camp.block({x, y, z}, blocks::stone());
    }
    camp.site.push_back(SetDayTime{18000});
    SetBlock spawner{cage, registry_block("spawner").raw(), std::nullopt, true,
                     PassiveSpawner{AnimalSpecies::cow, 6, 200, 200, 1, 3, 15, 2}};
    require(set_spawner_target(*spawner.spawner, EntityKind::zombie), "a zombie cage");
    camp.site.push_back(spawner);
    journey(camp, [&](Journey& h) {
        h.turns(20);
        const auto signals = h.selected({h.packet("add_entity"), h.packet("level_event"), h.packet("entity_event")});
        require(signals.size() >= 3 && protocol::open_packet(signals[0])->id == h.packet("add_entity"), "one mob appeared");
        auto spawn = protocol::open_packet(signals[0])->fields;
        const int number = spawn.varint().value();
        (void)spawn.uuid().value();
        require(spawn.varint() == protocol::ContentTables::for_protocol(h.bundle.protocol)->entity_type("minecraft:zombie").value() &&
                signals[1] == h.wire.level_event(2004, {0, 0, 3}, 0) && signals[2] == h.wire.entity_event(number, 20),
                "the client saw the zombie, smoke and birth event");
        h.dig(cage, 30);
        require(!h.engine->block_entity(level, cage).value() && h.inventory().slots[36].damage == 1,
                "the cage is gone and the tool wore");
    });
}

CIRCUIT_TEST("survival journey: buy the first enchantment with lapis") {
    Camp camp{{}, {items::diamond_pickaxe, 1}, {items::lapis_lazuli, 2}};
    camp.inventory.xp_level = 30;
    camp.block(bench, registry_block("enchanting_table"));
    journey(camp, [](Journey& h) {
        h.open();
        h.shift(30);
        h.shift(31);
        const auto prices = h.frames("container_set_data");
        const auto offers = h.inventory();
        require(offers.enchant_costs == std::array{2, 2, 6} && offers.enchant_clues == std::array{8, 8, 39} &&
                offers.enchant_clue_levels == std::array{1, 1, 1}, "the first pickaxe offers without bookshelves");
        for (int i = 0; i < 3; ++i)
            require(std::ranges::contains(prices, h.wire.container_data(h.window, i, offers.enchant_costs[i])),
                    "the menu shows the price of each offer");
        h.send(h.play("container_button_click").varint(h.window).varint(0).take());
        const auto inv = h.inventory();
        require(inv.xp_level == 29 && inv.enchant[1].count == 1 && !inv.enchant[0].components.empty(),
                "one level and one lapis paid");
        h.expect_slot(0, inv.enchant[0]);
        h.shift(0);
        h.close();
        require(h.count(items::diamond_pickaxe) == 1 && h.count(items::lapis_lazuli) == 1, "took the pick and spare lapis");
    });
}

CIRCUIT_TEST("survival journey: repair a worn iron pickaxe at the anvil") {
    Camp camp{{}, {items::iron_pickaxe, 1, 20}, {items::iron_ingot, 1}};
    camp.inventory.xp_level = 5;
    camp.block(bench, registry_block("anvil"));
    journey(camp, [](Journey& h) {
        h.open();
        h.shift(31);
        h.shift(32);
        const auto cost = h.inventory().anvil_cost;
        const auto repaired = h.inventory().anvil[2];
        require(repaired.item == items::iron_pickaxe && !repaired.damage && !repaired.components.empty(),
                "repaired tool with prior work");
        require(cost == 1 && std::ranges::contains(h.frames("container_set_data"), h.wire.container_data(h.window, 0, cost)),
                "a repair price in levels");
        h.shift(2);
        require(std::ranges::contains(h.frames("level_event"), h.wire.level_event(1030, {1, 0, 2}, 0)), "anvil use event");
        h.close();
        require(h.inventory().xp_level == 5 - cost && !h.count(items::iron_ingot) &&
                std::ranges::contains(h.inventory().slots, repaired), "took the repaired pickaxe");
    });
}

CIRCUIT_TEST("survival journey: light a portal and step into the Nether") {
    Camp camp{{items::flint_and_steel, 1}};
    for (int x : {0, 1}) for (int y : {-1, 3}) camp.block({x, y, 2}, blocks::obsidian());
    for (int x : {-1, 2}) for (int y : {0, 1, 2}) camp.block({x, y, 2}, blocks::obsidian());
    journey(camp, [](Journey& h) {
        h.drain();
        h.on({0, -1, 2});
        const auto portal = registry_block("nether_portal", {{"axis", "x"}});
        for (int x : {0, 1}) for (int y : {0, 1, 2})
            require(h.block({x, y, 2}) == portal, "the opening filled with portal blocks");
        require(!h.frames("section_blocks_update").empty(), "portal appeared on the client");
        h.move({.5, 0, 2.5});
        for (int i = 0; i < 90 && h.body().dimension == level; ++i) h.turns();
        const auto changes = h.frames("respawn");
        require(changes.size() == 1 && h.body().dimension == DimensionId::the_nether &&
                h.sessions.find(h.id)->dimension == DimensionId::the_nether, "one dimension change");
        auto fields = protocol::open_packet(changes.front())->fields;
        (void)fields.varint().value();
        require(fields.string(32767).value() == "minecraft:the_nether" && h.body().portal.cooldown,
                "Nether respawn and cooldown");
        h.confirm(2);
        h.turns();
        const auto feet = block_of(h.body().position);
        require(h.block(feet) == portal && h.block(feet.relative(Direction::down)) == blocks::obsidian(),
                "inside the new exit frame");
    });
}

CIRCUIT_TEST("survival journey: buy bread from a villager and collect the change") {
    Camp camp{{items::emerald, 3}};
    SpawnResident seller;
    seller.no_ai = true;
    seller.position = {.5, 0., 2.5};
    seller.profile.data.job = Profession::farmer;
    seller.profile.offers.push_back({{items::emerald, 2}, {}, {items::bread, 3}, 0, 1, 4, 0, 0, .05f, true});
    camp.site.push_back(seller);
    journey(camp, [](Journey& h) {
        const auto people = h.seen("minecraft:villager");
        require(people.size() == 1, "one seller");
        h.interact(people.front());
        const auto menus = h.selected({h.packet("open_screen"), h.packet("merchant_offers")});
        require(menus.size() == 2 && protocol::open_packet(menus[0])->id == h.packet("open_screen") &&
                protocol::open_packet(menus[1])->id == h.packet("merchant_offers"), "merchant and offers");
        h.window = protocol::open_packet(menus[0])->fields.varint().value();
        auto list = protocol::open_packet(menus[1])->fields;
        require(list.varint() == h.window && list.varint() == 1, "one advertised offer in that window");
        h.send(h.play("select_trade").varint(0).take());
        h.expect_slot(2, {items::bread, 3});
        h.shift(2);
        h.close();
        require(h.count(items::bread) == 3 && h.count(items::emerald) == 1, "one purchase and one emerald returned");
    });
}

void ride(Journey& h, std::string_view kind, bool horse) {
    const auto animals = h.seen(kind);
    require(animals.size() == 1, "one ride in view");
    const auto number = animals.front();
    h.interact(number);
    const auto id = h.body().vehicle;
    const std::array rider{h.sessions.find(h.id)->number};
    require(id.value && h.frames("set_passengers") == std::vector<Bytes>{h.wire.passengers(number, rider)}, "on board");
    h.confirm(2);
    if (horse) {
        h.send(h.play("player_command").varint(rider[0]).varint(h.bundle.protocol == 769 ? 7 : 5).varint(0).take());
        require(h.frames("horse_screen_open") == std::vector<Bytes>{h.wire.horse_screen(1, number)}, "horse equipment");
        h.window = 1;
        h.close();
    } else {
        h.send(h.play("paddle_boat").boolean(true).boolean(false).take());
        require(h.engine->entity(level, id)->boat().ride.read().paddles == 1, "rowing");
    }
    const auto from = h.engine->entity(level, id)->position;
    h.send(h.play("move_vehicle").f64(from.x).f64(from.y).f64(from.z + .5).f32(0).f32(0).boolean(horse).take());
    require(h.engine->entity(level, id)->position.z == from.z + .5 && h.body().vehicle == id &&
            h.frames("move_vehicle").empty(), "the driver steered forward without a correction");
    if (h.bundle.protocol == 769) h.send(h.play("player_command").varint(rider[0]).varint(0).varint(0).take());
    else h.send(h.play("player_input").u8(0x20).take());
    require(!h.body().vehicle.value && h.frames("set_passengers") == std::vector<Bytes>{h.wire.passengers(number, {})},
            "dismounted and the seat emptied");
    h.confirm(3);
    h.turns();
}

CIRCUIT_TEST("survival journey: board a boat, paddle and get out") {
    Camp camp{};
    for (int x = -1; x <= 1; ++x) for (int z = 1; z <= 4; ++z) camp.block({x, -1, z}, blocks::water_source());
    SummonEntity boat{"minecraft:oak_boat", {.5, 0., 2.5}, {}};
    boat.boat.emplace();
    camp.site.push_back(boat);
    journey(camp, [](Journey& h) { ride(h, "minecraft:oak_boat", false); });
}

CIRCUIT_TEST("survival journey: mount a tame horse and open its equipment") {
    Camp camp{};
    SpawnGroundMob horse{.species = GroundSpecies::horse, .position = {.5, 0., 2.5}, .health = 53.f, .no_ai = true};
    auto& gear = horse.equipment.emplace(EquipmentProfile::initial(horse.species));
    std::get<MountData>(gear.data).tame = true;
    gear.at(GearSlot::saddle) = {items::saddle, 1};
    camp.site.push_back(horse);
    journey(camp, [](Journey& h) { ride(h, "minecraft:horse", true); });
}

CIRCUIT_TEST("survival journey: die in a fall, respawn and fetch the dropped tools") {
    Camp camp{{items::stone_axe, 1, 4}, {items::iron_pickaxe, 1, 20}};
    camp.inventory.avatar->position = {.5, 26., 1.5};
    camp.inventory.avatar->on_ground = false;
    journey(camp, [](Journey& h) {
        h.drain();
        for (double y = 24; y >= 0; y -= 2) h.move({.5, y, 1.5}, y == 0);
        require(h.body().living.dead && h.frames("player_combat_kill").size() == 1 &&
                !h.count(items::stone_axe) && !h.count(items::iron_pickaxe), "death screen and an empty bag");
        h.send(h.play("client_command").varint(0).take());
        require(h.frames("respawn").size() == 1 && !h.body().living.dead && h.body().last_death, "back at spawn");
        h.confirm(2);
        h.turns(45);
        require(!h.count(items::stone_axe) && !h.count(items::iron_pickaxe), "the drops await the player");
        for (int i = 0; i < 2; ++i) {
            const auto world = h.engine->dump();
            const auto& bodies = world.overworld().entities;
            const auto drop = std::ranges::find(bodies, EntityKind::item, &Entity::kind);
            if (drop == bodies.end()) break;
            h.move({drop->position.x, 0, drop->position.z});
            h.turns(2);
        }
        const auto inv = h.inventory();
        require(h.frames("take_item_entity").size() == 2 &&
                std::ranges::contains(inv.slots, ItemStack{items::stone_axe, 1, 4}) &&
                std::ranges::contains(inv.slots, ItemStack{items::iron_pickaxe, 1, 20}), "both tools back with their wear");
    });
}
} // namespace
} // namespace circuit::test::avatar
