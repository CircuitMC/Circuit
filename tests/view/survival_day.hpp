// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "live_world.hpp"
#include <format>
#include <circuit/gameplay/effects.hpp>

namespace circuit::test::live {
using app::World;

// The swamp oaks recorded in stock_world_cases.cpp. Put the shared spawn
// beside the tree so that no search, teleport or supplied wood is needed.
struct FirstDay : Live {
    BlockPos root;
    BlockPos table{root.relative(Direction::east)};
    BlockPos chest{root.relative(Direction::south)};
    int window{};

    FirstDay(const char* version, const char* jar, const char* reports, BlockPos tree)
        : Live(version, app::parse_config("player-rules=survival\nentity-namespace=6514614b-38ea-4024-b27d-e4754881f540\n"
                                         "seed=20261223\nview-distance=2\nsimulation-distance=2\nlog-sync-ticks=1000\n"
                                         "game-rule.spawnChunkRadius=0\ngame-rule.spawnRadius=0\n")), root(tree) {
        config.packs = {jar, {}, reports};
        world = std::make_unique<World>(config, World::Open::play);
        require(world->biomes() && world->loaded_data()->recipe_book, "generated terrain and the recipe book");
        world->commands().admit(SetWorldSpawn{root.relative(Direction::west), 0}).value();
        world->advance();
        enter();
    }

    void enter() {
        view::Sessions::Config options{config.players, config.view, config.simulation, 128, world->next_ticket(),
                                       [this](const auto&) { return world->spawn(); }, config.game_mode};
        options.data = world->loaded_data();
        options.use_spawn_radius = config.player_rules;
        options.difficulty = world->difficulty();
        options.biomes = world->biomes();
        options.hashed_seed = world->hashed_seed();
        options.host_rules = world->host_rules();
        attach(std::move(options));
        require(here() && !body().game_mode && !body().living.dead, "entered in survival");
    }

    PlayerInventory inventory() { return world->engine().player(player).value(); }
    PlayerAvatar body() { return inventory().avatar.value(); }
    BlockState block(BlockPos p) { return world->engine().block(level, p).value(); }
    BlockEntity storage() { return world->engine().block_entity(level, chest).value().value(); }
    void ticks(int n) { while (n-- > 0) turn(); }

    void move(BlockPos p) {
        input(packets.play("move_player_pos").f64(p.x + .5).f64(p.y).f64(p.z + .5).u8(1).take());
        turn();
        const auto at = body().position;
        require(block_of(at) == p && body().on_ground,
                std::format("standing at the oak {} {} {}, not at {} {} {}", p.x, p.y, p.z, at.x, at.y, at.z));
    }

    int find(std::uint16_t kind) {
        const auto slots = inventory().slots;
        for (int i = 9; i <= 44; ++i)
            if (slots[i].item == kind) return i;
        std::string ground;
        for (const auto& l : world->engine().dump().levels)
            for (const auto& e : l.entities)
                if (e.kind == EntityKind::item)
                    ground += " " + std::string(items::info(e.item().stack.item)->name) + " at " + std::to_string(e.position.x) +
                              " " + std::to_string(e.position.y) + " " + std::to_string(e.position.z);
        throw std::runtime_error("missing " + std::string(items::info(kind)->name) + "; on the ground:" + ground);
    }
    // A drop can roll out of reach. Walk over its cell, then return to the oak.
    void fetch(std::uint16_t kind) {
        const auto slots = inventory().slots;
        if (std::ranges::find(slots, kind, &ItemStack::item) != slots.end()) return;
        for (const auto& l : world->engine().dump().levels)
            for (const auto& e : l.entities) {
                if (e.kind != EntityKind::item || e.item().stack.item != kind) continue;
                const auto step = [&](int y) {
                    input(packets.play("move_player_pos").f64(std::floor(e.position.x) + .5).f64(y)
                              .f64(std::floor(e.position.z) + .5).u8(0).take());
                    turn();
                };
                const int ground = block_of(e.position).y;
                require(std::abs(e.position.x - root.x) < 5 && std::abs(e.position.z - root.z) < 5 && ground <= root.y,
                        "the drop lies near the oak");
                for (int y = root.y; y >= ground; --y) step(y);
                ticks(2);
                // Back the way it came: along x first, since the longer way
                // of a move goes first and the trees leave no other gap.
                step(root.y);
                input(packets.play("move_player_pos").f64(root.x + .5).f64(root.y).f64(std::floor(e.position.z) + .5).u8(0).take());
                turn();
                return move(root);
            }
    }
    void hold(std::uint16_t kind) {
        const int hotbar = find(kind) - 36;
        require(hotbar >= 0, "item in hotbar");
        input(packets.play("set_carried_item").i16(hotbar).take());
        turn();
        require(body().held == hotbar, "selected hand");
    }

    void harvest() {
        // The first pickup goes into slot zero while the next dig is in
        // progress. Leave the selected hand free throughout.
        input(packets.play("set_carried_item").i16(8).take());
        move(root.relative(Direction::west));
        const auto dig = [&](int y, int status) {
            input(packets.play("player_action").varint(status).position({root.x, root.y + y, root.z})
                      .i8(4).varint(++sequence).take());
        };
        for (int y : {1, 0, 2, 3, 4}) {
            const auto log = root.relative(Direction::up, y);
            require(block(log) == registry_block("oak_log"), "generated oak log");
            dig(y, 0);
            ticks(60);
            require(slot(36 + body().held).empty(), "digging by hand");
            dig(y, 2);
            turn();
            require(block(log).is_air(), "the log broke");
            if (y == 0) move(root);
        }
        ticks(24);
        require(slot(find(items::oak_log)).count == 5, "one log per block, picked up from the ground");
        require(inventory().knowledge.data().recipes.contains("minecraft:oak_planks"), "oak planks unlocked");
    }

    void click(int index, int button = 0, int mode = 0) {
        input(packets.play("container_click").varint(window).varint(0).i16(index).i8(button).varint(mode).varint(0).u8(0).take());
        turn();
    }
    void fill(std::uint16_t kind, std::initializer_list<int> cells) {
        const int source = find(kind) + (window ? table_slots - 9 : 0);
        click(source);
        for (auto cell : cells) click(cell, 1);
        if (!inventory().cursor.empty()) click(source);
    }
    void craft(std::uint16_t kind) {
        const auto inv = inventory();
        require((window ? inv.table[0] : inv.slots[0]).item == kind, items::info(kind)->name);
        click(0, 0, 1);
    }
    void build(std::uint16_t kind, BlockPos p) {
        hold(kind);
        use(p.relative(Direction::down));
        turn();
        require(!block(p).is_air() && slot(36 + body().held).empty(), "survival placement consumed the result");
    }
    void open_at(BlockPos p) {
        use(p);
        turn();
        const auto frames = selected(id, read, "open_screen");
        require(frames.size() == 1, std::format("{} windows opened at {} {} {} from {} {} {}, loading {}, sleeping {}", frames.size(), p.x, p.y, p.z,
                                                body().position.x, body().position.y, body().position.z, int(body().loading), body().sleeping_at.has_value()));
        window = protocol::open_packet(frames.front()).value().fields.varint().value();
    }
    void close() {
        input(packets.play("container_close").varint(window).take());
        turn();
        window = 0;
    }

    void workshop() {
        click(find(items::oak_log));
        click(1);
        craft(items::oak_planks);
        require(slot(find(items::oak_planks)).count == 20, "all five logs became planks");
        fill(items::oak_planks, {1, 2, 3, 4});
        craft(items::crafting_table);
        fill(items::oak_planks, {1, 3});
        craft(items::stick);
        build(items::crafting_table, table);
        open_at(table);
        fill(items::oak_planks, {1, 2, 4});
        fill(items::stick, {5, 8});
        craft(items::wooden_axe);
        fill(items::oak_planks, {1, 2, 3, 4, 6, 7, 8, 9});
        craft(items::chest);
        close();
        build(items::chest, chest);
        open_at(chest);
        require(inventory().viewing == chest, "looking into the placed chest");
        click(27 + find(items::oak_planks) - 9, 0, 1);
        close();
        require(storage().slots[0] == ItemStack{items::oak_planks, 3}, "spare planks in the chest");
    }

    int sighting(std::size_t& from, std::initializer_list<std::string_view> species) {
        const auto* tables = protocol::ContentTables::for_protocol(config.bundle().protocol);
        for (const auto& frame : selected(id, from, "add_entity")) {
            auto packet = protocol::open_packet(frame).value();
            const auto number = packet.fields.varint().value();
            packet.fields.uuid().value();
            const auto type = packet.fields.varint().value();
            for (const auto name : species)
                if (tables->entity_type(name) == type) return number;
        }
        return 0;
    }

    void meal() {
        // Keep the prey within reach for a reproducible attack. The food
        // comes through the entity drop and pickup rules.
        hold(items::wooden_axe);
        ticks(25);
        auto from = network->delivered(id).frames.size();
        turn({SpawnAnimal{AnimalSpecies::chicken, {root.x + .5, double(root.y), root.z - .5}, 0, 0, 6000}});
        const int target = sighting(from, {"minecraft:chicken"});
        require(target, "the client sees the chicken");
        input(packets.play("interact").varint(target).varint(1).boolean(false).take());
        turn();
        turn({PlayerEffect{player, effects::id("hunger").value(), 255, 20}});
        ticks(22);
        require(body().food < 20 && !body().saturation, "hunger used saturation and food");
        fetch(items::chicken);
        hold(items::chicken);
        input(packets.play("use_item").varint(0).varint(++sequence).f32(0).f32(0).take());
        ticks(33);
        require(body().food == 20 && slot(36 + body().held).empty(), "ate the meat");
        turn({PlayerHurt{player, 2, std::to_underlying(Harm::magic)}});
        const auto hurt = body().living.health;
        require(hurt < 20, "damage landed");
        ticks(12);
        require(body().living.health > hurt, "regenerated after eating");
    }

    void night() {
        // Skip the long afternoon. Let the day and weather clocks run
        // through dusk and the start of visible rain.
        auto from = network->delivered(id).frames.size();
        turn({SetDayTime{12990}, SetWeather{WeatherKind::rain, 1000}});
        ticks(25);
        const auto sky = world->engine().globals();
        require(sky.day_time > 13000 && sky.weather.rain_visible() && sky.weather.rain_time < 1000, "night and rain");
        // The monsters in the caves below fill most of the limit, so that it
        // can take a while until one more comes.
        int monster = 0;
        for (int i = 0; i < 60 && !monster; ++i) {
            ticks(10);
            monster = sighting(from, {"minecraft:zombie", "minecraft:skeleton", "minecraft:spider", "minecraft:creeper",
                                      "minecraft:slime", "minecraft:drowned", "minecraft:witch"});
        }
        require(monster, "a naturally spawned monster reached the client at night");
        turn({PlayerHurt{player, 100, std::to_underlying(Harm::kill)}});
        require(body().living.dead, "death");
        input(packets.play("client_command").varint(0).take());
        turn();
        input(packets.play("accept_teleportation").varint(2).take());
        turn();
        require(!body().living.dead && body().living.health == 20 && body().food == 20 && body().last_death,
                "a new body remembers the death");
    }

    void reopen() {
        network->leave(id);
        turn();
        world->save(sessions->next_ticket(), World::SavePoint::shutdown);
        const auto before = world->engine().dump();
        require(before.spawn_monsters && before.spawn_water_ambient &&
                inventory().knowledge.data().advancements.contains("minecraft:story/root"),
                "spawning and advancement progress");
        sessions.reset();
        world.reset();
        world = std::make_unique<World>(config, World::Open::play);
        require(world->engine().dump() == before, "the complete world and player survived a cold start");
        enter();
        require(body().last_death && block(root.relative(Direction::up, 3)).is_air() &&
                block(table) == registry_block("crafting_table"), "same player, cut tree and workshop");
        // The world spawn lies below the tree, so the new body stood on its leaves
        // (travel/landing, "exactly on cave").
        move(root.relative(Direction::west));
        open_at(chest);
        require(inventory().viewing == chest && storage().slots[0] == ItemStack{items::oak_planks, 3},
                "the returning player can take the stored planks");
    }
};
} // namespace circuit::test::live
