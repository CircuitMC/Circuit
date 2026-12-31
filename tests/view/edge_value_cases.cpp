// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/server_data.hpp"
#include "scene_fixture.hpp"
#include <circuit/gameplay/block.hpp>
#include <circuit/gameplay/game_data.hpp>

// Values that commands and saves may hold and every client has to be sent.
namespace circuit::test::scene {
namespace {
// A position keeps twelve bits of its height (observed: 5000 arrives as 904).
constexpr BlockPos folded{3, 904, 3};

Bytes packed(BlockPos p) { return protocol::Writer{}.position({p.x, p.y, p.z}).take(); }
bool holds(const Bytes& frame, const Bytes& part) { return !std::ranges::search(frame, part).empty(); }

CIRCUIT_TEST("a world spawn beyond the packed height reaches players who are there, join and respawn") {
    for (auto version : releases) {
        Scene h(version, 0);
        const auto point = h.packet("set_default_spawn_position");
        // The sessions admit players up to 4096.
        constexpr BlockPos home{3, 3000, 3}, shown{3, -1096, 3};
        const auto arrived = [&](net::ConnId id, std::size_t& from) {
            const auto frames = h.selected(id, from, {point});
            return !frames.empty() && std::ranges::all_of(frames, [](const auto& f) { return holds(f, packed(shown)); });
        };
        h.tick({SetWorldSpawn{home, 0}});
        require(arrived(h.id, h.read), "the player in the world");
        const auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
        h.tick();
        std::size_t cursor{};
        require(arrived(peer->id(), cursor), "a player who joins");
        h.command("kill @s");
        for (int i = 0; i < 3; ++i) h.tick();
        h.drain();
        h.input(h.play("client_command").varint(0).take());
        for (int i = 0; i < 3; ++i) h.tick();
        require(!h.network.delivered(h.id).kicked && h.engine->player(player)->avatar->living.health > 0, "the player respawns");
    }
}

CIRCUIT_TEST("homes and treasure beyond the packed height are shown folded") {
    for (auto version : releases) {
        Scene h(version);
        const auto summon = [&](std::string_view text) {
            h.drain();
            h.run(text);
            const auto frames = h.selected({h.packet("set_entity_data")});
            require(std::ranges::any_of(frames, [](const auto& f) { return holds(f, packed(folded)); }), text);
            for (int i = 0; i < 2; ++i) h.tick();
        };
        summon("summon creaking 5.5 0 5.5 {home_pos:[I;3,5000,3],NoAI:1b}");
        if (h.bundle.protocol == 769) {
            summon("summon turtle 5.5 0 5.5 {HomePosX:3,HomePosY:5000,HomePosZ:3,NoAI:1b}");
            summon("summon turtle 5.5 0 5.5 {TravelPosX:3,TravelPosY:5000,TravelPosZ:3,NoAI:1b}");
            summon("summon dolphin 5.5 0 5.5 {TreasurePosX:3,TreasurePosY:5000,TreasurePosZ:3,NoAI:1b}");
        }
    }
}

CIRCUIT_TEST("an ominous item spawner shows the count of its stack and drops one item") {
    for (auto version : releases) for (int count : {1, 5, 64}) {
        Scene h(version);
        h.run(std::format("summon ominous_item_spawner 5.5 2 5.5 {{item:{{id:\"minecraft:arrow\",count:{}}},spawn_item_after_ticks:20}}", count));
        const auto frames = h.selected({h.packet("set_entity_data")});
        require(!frames.empty(), "the item is shown");
        auto r = protocol::open_packet(frames.front()).value().fields;
        (void)r.varint().value();
        require(r.u8().value() == 8 && r.varint().value() == 7 && r.varint().value() == count, "the whole stack");
        for (int i = 0; i < 25; ++i) h.tick();
        const auto seen = h.look();
        require(seen.born.size() == 1 && seen.gone.size() == 1 && std::ranges::count(seen.effects, 3021) == 1 &&
                h.bodies(EntityKind::arrow).size() == 1, "one arrow replaces it");
    }
}

CIRCUIT_TEST("summoned ominous items warn and launch above the build limit") {
    for (auto version : releases) for (const int y : {330, 3000}) {
        Scene h(version);
        h.stand({3.5, double(y), 5.5});
        h.drain();
        h.run(std::format("summon ominous_item_spawner 5.5 {} 5.5 {{item:{{id:\"minecraft:arrow\",count:1}},spawn_item_after_ticks:40}}", y));
        for (int i = 0; i < 5; ++i) h.tick();
        const auto cues = h.look();
        const auto warning = std::ranges::find(cues.sounds, "minecraft:block.trial_spawner.about_to_spawn_item", &Scene::Cue::name);
        require(warning != cues.sounds.end() && warning->at == Vec3{5.5, y + .5, 5.5}, "sound keeps the holder's height");
        for (int i = 0; i < 35; ++i) h.tick();
        const auto frames = h.selected({h.packet("level_event")});
        const auto at = packed({5, y == 330 ? 330 : -1096, 5});
        require(std::ranges::count_if(frames, [&](const auto& frame) {
            auto fields = protocol::open_packet(frame).value().fields;
            return fields.i32().value() == 3021 && holds(frame, at);
        }) == 1 && h.bodies(EntityKind::arrow).size() == 1, "one launch at the packed height");
    }
}

CIRCUIT_TEST("bad omen above the build limit turns a trial spawner ominous") {
    for (auto version : releases) {
        Scene h(version, 0);
        trial::Config config;
        config.potentials.emplace_back().data.id = "minecraft:zombie";
        trial::Spawner s;
        s.normal = s.ominous = config;
        const auto id = registry::find_block(h.bundle.schema.content_release, "trial_spawner").value();
        SetBlock set{{4, 318, 4}, BlockState::registered(registry::block(id).default_state).raw(), {}, true};
        set.trial = trial::Record(s);
        h.stand({4.5, 321, 4.5});
        h.tick({SetGameRule{"doMobSpawning", 1}, set});
        h.command("effect give @s bad_omen 60 0");
        h.drain();
        Scene::Seen seen;
        for (int i = 0; i < 40 && !std::ranges::count(seen.effects, 3020); ++i) {
            h.tick();
            seen = h.look();
        }
        require(std::ranges::count(seen.effects, 3020) == 2, "the effect at the eyes and at the spawner");
    }
}

CIRCUIT_TEST("a villager with a job site and no profession takes the job of the site and works") {
    for (auto version : releases) {
        Scene h(version);
        h.tick({SetDayTime{3000}, h.cell({6, 0, 6}, "composter")});
        h.run("summon villager 5.5 0 6.5 {VillagerData:{profession:\"minecraft:none\",level:1,type:\"minecraft:plains\"},"
              "Brain:{memories:{\"minecraft:job_site\":{value:{dimension:\"minecraft:overworld\",pos:[I;6,0,6]}}}}}");
        const auto number = h.look().born.at(0);
        int happy{}, work{};
        for (int i = 0; i < 1500 && !work; ++i) {
            h.tick();
            const auto seen = h.look();
            happy += static_cast<int>(std::ranges::count(seen.status, std::pair{number, 14}));
            work += seen.heard("minecraft:entity.villager.work_farmer");
            const auto job = h.bodies(EntityKind::villager).at(0).resident().profile.data.job;
            require(i < 60 || job == Profession::farmer, "the composter makes a farmer");
        }
        require(happy == 1 && work == 1, "one sign of the new job, then the sound of the work");
    }
}

CIRCUIT_TEST("a nitwit with a job site neither works nor changes") {
    for (auto version : releases) {
        Scene h(version);
        h.tick({SetDayTime{3000}, h.cell({6, 0, 6}, "composter")});
        h.run("summon villager 5.5 0 6.5 {VillagerData:{profession:\"minecraft:nitwit\",level:1,type:\"minecraft:plains\"},"
              "Brain:{memories:{\"minecraft:job_site\":{value:{dimension:\"minecraft:overworld\",pos:[I;6,0,6]}}}}}");
        for (int i = 0; i < 400; ++i) h.tick();
        require(h.bodies(EntityKind::villager).at(0).resident().profile.data.job == Profession::nitwit, "still a nitwit");
    }
}

// The experiment changes where a minecart rests on its rail.
std::shared_ptr<const server::ServerData> improvements(const char* version) {
    const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
    auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {}).value());
    auto game = std::make_shared<GameData>();
    game->minecart_improvements = true;
    data->game = std::move(game);
    return data;
}

CIRCUIT_TEST("a minecart can be placed in a frozen world with the minecart improvements") {
    constexpr BlockPos track{0, 0, 2};
    using enum blocks::RailShape;
    struct Placement { blocks::RailShape shape; Vec3 position; bool improved{true}; };
    constexpr Placement placements[]{
        {north_south, {.5, .1, 2.5}}, {ascending_south, {.5, .6, 2.5}},
        {south_east, {.75, .1, 2.75}}, {south_west, {.25, .1, 2.75}},
        {north_east, {.75, .1, 2.25}}, {north_west, {.25, .1, 2.25}},
        {south_east, {.5, .0625, 2.5}, false},
    };
    for (auto version : releases) for (const auto& [shape, position, improved] : placements) {
        const auto data = improved ? improvements(version) : nullptr;
        Host h(version, portal_rules, nullptr, 0, false, data);
        h.join();
        h.tick();
        h.tick({place({0, 0, 3}, blocks::stone()),
                place(track, blocks::rail(blocks::RailKind::rail, shape)),
                SetPlayerSlot{player, hotbar_first, {items::minecart, 1}}});
        h.tick();
        h.selected({});
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        if (data) options.data = data->game;
        const auto initial = h.engine->dump();
        const auto still = runtime::server_engine_factory()(h.bundle, 7, options, &initial);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        h.input(h.play("use_item_on").varint(0).position({track.x, track.y, track.z}).varint(1)
                    .f32(.5f).f32(.125f).f32(.5f).boolean(false).boolean(false).varint(1).take());
        h.sessions.process(h.network, h.out, *still);
        const auto commands = h.queue.drain();
        const auto receipt = h.engine->apply_command_prefix(commands);
        require(receipt.cart_births.size() == 1, "the cart is placed");
        require(receipt.cart_births.front().position == position, "the engine places the cart on the selected track");
        auto wrong = receipt;
        wrong.cart_births.front().position.y += .25;
        bool refused{};
        try { h.sessions.commit_prefix(commands, wrong); } catch (const std::logic_error&) { refused = true; }
        require(refused, "a cart off its rail is no receipt");
        h.sessions.commit_prefix(commands, receipt);
        h.sessions.publish(*still, h.out);
        h.out.flush();
        const auto frames = h.selected({h.packet("add_entity"), h.packet("move_minecart_along_track")});
        require(frames.size() == (improved ? 2u : 1u) && protocol::open_packet(frames.front())->id == h.packet("add_entity"),
                "one appearance and a path only with the experiment");
        if (improved) {
            auto path = protocol::open_packet(frames.back()).value();
            require(path.id == h.packet("move_minecart_along_track") && path.fields.varint().value() > 0 &&
                    path.fields.varint() == 1 && path.fields.f64() == position.x &&
                    path.fields.f64() == position.y && path.fields.f64() == position.z, "one step at the placement position");
        }
        h.engine->advance({});
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(h.selected({h.packet("add_entity")}).empty(), "the thaw does not repeat it");
    }
}
} // namespace
} // namespace circuit::test::scene
