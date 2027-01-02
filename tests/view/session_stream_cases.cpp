// SPDX-License-Identifier: AGPL-3.0-only
// What two players who share a world are told, against the recorded streams
// of official servers (seen/sessions).
#include "avatar_fixture.hpp"
#include "presence.hpp"
#include "../../src/view/command_help.hpp"
#include "../../src/view/footsteps.hpp"
#include "../../src/protocol/sound_tables.hpp"
#include "../../src/server/sound_seed.hpp"
#include <algorithm>
#include <set>

namespace circuit::test::avatar {
namespace {
using Frames = std::vector<Bytes>;

struct Pair {
    Host h;
    net::ConnId bob{};
    std::size_t read{};

    explicit Pair(const char* version, std::shared_ptr<const view::CommandHelp> help = {})
        : h(version, portal_rules, nullptr, 0, true, {}, false, 2, false, runtime::server_engine_factory(),
            std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, std::move(help)) {
        h.join();
        bob = enter("Bob", 6);
    }
    net::ConnId enter(std::string name, std::uint64_t id) {
        const auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {protocol::Uuid{1, id}.text(), std::move(name), false, {}}, "en_us", 2, 127, 1});
        h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
        h.tick();
        return peer->id();
    }
};

CIRCUIT_TEST("arrivals and departures are translated yellow lines with the name of the player") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Pair s(version);
        auto& h = s.h;
        const std::vector chat{h.packet("system_chat")};
        require(h.selected(chat) == Frames{presence(h.wire, {1, 6}, "Bob", true)}, "alice reads that bob came");
        require(h.selected(s.bob, s.read, chat).empty(), "and bob does not");
        h.network.leave(h.id);
        h.tick();
        require(h.selected(s.bob, s.read, chat) == Frames{presence(h.wire, {1, 5}, "Alice", false)}, "bob reads that alice left");
    }
}

CIRCUIT_TEST("a player appears in one bundle with the data of the body") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Pair s(version);
        auto& h = s.h;
        const auto delimiter = h.packet("bundle_delimiter");
        std::vector<std::int32_t> order;
        for (const auto& frame : h.selected({delimiter, h.packet("add_entity"), h.packet("set_entity_data"), h.packet("update_attributes")}))
            order.push_back(protocol::open_packet(frame).value().id);
        const auto begin = std::ranges::find(order, h.packet("add_entity"));
        require(begin != order.end() && begin != order.begin() && begin[-1] == delimiter, "the bundle opens before the spawn");
        const auto end = std::find(begin, order.end(), delimiter);
        require(end != order.end() && std::find(begin, end, h.packet("set_entity_data")) != end, "the data is inside");
    }
}

CIRCUIT_TEST("other operators read the answers to effects, experience, modes and deaths") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        Pair s(version, view::operator_menu(bundle, 2, true, true, {.operations = true}).help);
        auto& h = s.h;
        h.tick();
        for (const auto& [command, key] : std::initializer_list<std::pair<const char*, const char*>>{
                 {"effect give Alice speed 5", "commands.effect.give.success.single"},
                 {"xp add Alice 10 points", "commands.experience.add.points.success.single"},
                 {"gamemode creative", "commands.gamemode.success.self"},
                 {"gamemode survival", "commands.gamemode.success.self"},
                 {"kill Alice", "commands.kill.success.single"}}) {
            h.selected(s.bob, s.read, {});
            h.command(command);
            h.tick();
            h.tick();
            std::vector<std::string> told;
            for (const auto& frame : h.selected(s.bob, s.read, {h.packet("system_chat")})) {
                auto packet = protocol::open_packet(frame).value();
                const auto line = protocol::nbt::read_network(packet.fields).value();
                if (const auto* kind = line.find("translate"); kind && kind->text() == "chat.type.admin")
                    told.push_back(std::string(line.find("with")->items().at(1).find("translate")->text()));
            }
            require(told == std::vector<std::string>{key}, std::string(version) + " " + command);
        }
    }
}

CIRCUIT_TEST("sounds that follow each other have seeds far apart") {
    std::set<std::uint64_t> high;
    for (std::uint64_t n = 0; n < 256; ++n) high.insert(server::scatter(n) >> 48);
    require(server::scatter(0) == 0 && high.size() > 250, "the upper bits differ too");
}

CIRCUIT_TEST("a walking player is heard by others alone, every five thirds of a block") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Pair s(version);
        auto& h = s.h;
        for (int i = 0; i < 5; ++i) h.tick();
        h.move(.5);
        h.tick();
        h.selected(s.bob, s.read, {});
        h.selected({});
        const auto sound = view::footsteps::step(h.engine->block(level, {0, -1, 0}).value(), h.bundle.protocol).value();
        // The seed of a sound fills the last eight bytes.
        std::vector<Bytes> heard;
        const auto cut = [](Bytes frame) { return Bytes(frame.begin(), frame.end() - 8); };
        int moves{}, syncs{};
        for (int step = 1; step <= 40; ++step) {
            h.move(.5 + step * .2);
            h.tick();
            for (const auto& frame : h.selected(s.bob, s.read, {h.packet("sound"), h.packet("move_entity_pos"), h.packet("entity_position_sync")})) {
                const auto id = protocol::open_packet(frame)->id;
                moves += id == h.packet("move_entity_pos");
                syncs += id == h.packet("entity_position_sync");
                if (id != h.packet("sound")) continue;
                require(cut(frame) == cut(h.wire.named_sound(sound.name, {.5 + step * .2, 0, .5}, sound.volume, sound.pitch, 0,
                                                             server::Wire::SoundCategory::player)), "the sound of the floor at the feet");
                heard.push_back(frame);
            }
        }
        require(heard.size() == 4, "four steps in eight blocks, not " + std::to_string(heard.size()));
        require(moves == 20 && !syncs, "and a relative packet every second tick, not " + std::to_string(moves));
        require(h.selected({h.packet("sound")}).empty(), "the walker hears the own steps without the server");
    }
}

CIRCUIT_TEST("a player and a cow who fall into water are heard once, and then swim") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Pair s(version);
        auto& h = s.h;
        std::vector<CommandBody> pool;
        for (int x = 1; x <= 6; ++x)
            for (int z = -2; z <= 3; ++z)
                for (int y = 0; y < 4; ++y)
                    pool.push_back(place({x, y, z}, x == 1 || x == 6 || z == -2 || z == 3 ? gameplay::blocks::glass() : gameplay::blocks::water_source()));
        h.tick(pool);
        const auto fall = [&](double y, bool ground) {
            h.input(h.play("move_player_pos").f64(3.5).f64(y).f64(.5).u8(ground).take());
            h.tick();
        };
        h.command("tp Alice 3.5 6 0.5");
        h.tick();
        h.confirm(2);
        h.tick();
        h.selected(s.bob, s.read, {});
        std::vector<Bytes> heard;
        const auto collect = [&] {
            for (auto& frame : h.selected(s.bob, s.read, {h.packet("sound")})) heard.push_back(std::move(frame));
        };
        // Two blocks of free fall, then she sinks.
        double y = 6, speed = 0;
        while (y > 1) {
            speed = y > 3.9 ? (speed - .08) * .98 : -.2;
            y += speed;
            fall(y, false);
            collect();
        }
        require(heard.size() == 1, "one splash, not " + std::to_string(heard.size()));
        const std::vector<Bytes> own = h.selected({h.packet("sound")});
        require(own.empty(), "her client plays it itself");
        // Id, category, place, volume, pitch and seed.
        const auto named = [&](const auto& sound, std::string_view name) {
            return protocol::detail::sound_table(h.bundle.protocol)[static_cast<std::size_t>(sound.event)] == name;
        };
        const auto read = [&](const Bytes& frame) {
            auto packet = protocol::open_packet(frame).value();
            auto& in = packet.fields;
            struct Sound { int event, group; float volume, pitch; } sound{};
            sound.event = in.varint().value() - 1;
            sound.group = in.varint().value();
            for (int i = 0; i < 3; ++i) (void)in.i32();
            sound.volume = in.f32().value();
            sound.pitch = in.f32().value();
            return sound;
        };
        const auto splash = read(heard[0]);
        require(named(splash, "minecraft:entity.player.splash") && splash.group == 7, "the splash of a player");
        require(splash.volume > .05f && splash.volume < .25f && splash.pitch >= .6f && splash.pitch <= 1.4f, "as loud as the fall");
        heard.clear();
        h.command("summon cow 4.5 5.5 1.5");
        for (int i = 0; i < 20; ++i) {
            h.tick();
            collect();
        }
        const auto cow = std::ranges::count_if(heard, [&](const Bytes& frame) {
            const auto sound = read(frame);
            return named(sound, "minecraft:entity.generic.splash") && sound.group == 6;
        });
        require(cow == 1, "one splash of the cow, not " + std::to_string(cow));
    }
}

// The counts and sounds of tools/probe/topics/seen/wakes and landings.
CIRCUIT_TEST("a player and a cow who land raise dust, and others hear the fall") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Pair s(version);
        auto& h = s.h;
        const bool older = h.bundle.protocol == 769;
        h.command("tp Alice 3.5 6 0.5");
        h.tick();
        h.confirm(2);
        h.tick();
        h.selected(s.bob, s.read, {});
        h.selected({});
        const auto names = [&](const std::vector<Bytes>& frames) {
            std::vector<std::string> heard;
            for (const auto& frame : frames) {
                auto packet = protocol::open_packet(frame).value();
                heard.emplace_back(protocol::detail::sound_table(h.bundle.protocol)[static_cast<std::size_t>(packet.fields.varint().value() - 1)]);
            }
            return heard;
        };
        std::vector<Bytes> dust, own, sounds;
        const auto tick = [&] {
            h.tick();
            for (auto& frame : h.selected(s.bob, s.read, {h.packet("level_particles"), h.packet("sound")}))
                (protocol::open_packet(frame)->id == h.packet("sound") ? sounds : dust).push_back(std::move(frame));
            for (auto& frame : h.selected({h.packet("level_particles"), h.packet("sound")})) own.push_back(std::move(frame));
        };
        for (double y = 6, speed = 0; y > 0;) {
            speed = (speed - .08) * .98;
            y = std::max(0., y + speed);
            h.input(h.play("move_player_pos").f64(3.5).f64(y).f64(.5).u8(y == 0).take());
            tick();
        }
        const std::vector<Bytes> burst{h.wire.landing_particles({3.5, 0, .5}, 1, older ? 60 : 50)};
        require(dust == burst && own == burst, "dust for both, and no sound for her");
        const auto heard = names(sounds);
        require(heard.size() == 3 && heard[0] == "minecraft:entity.player.small_fall" && std::ranges::contains(heard, "minecraft:block.stone.fall"),
                "three sounds of her fall, not " + std::to_string(heard.size()));
        dust.clear();
        sounds.clear();
        h.command("summon cow 4.5 9.5 1.5");
        for (int i = 0; i < 22; ++i) tick();
        require(dust == std::vector<Bytes>{h.wire.landing_particles({4.5, 0, 1.5}, 1, older ? 90 : 80)}, "one burst under the cow");
        const auto cow = names(sounds);
        for (const auto name : {"minecraft:entity.generic.big_fall", "minecraft:block.stone.fall", "minecraft:entity.cow.hurt"})
            require(std::ranges::count(cow, name) == 1, std::string("once ") + name);
    }
}

CIRCUIT_TEST("the score follows points, not levels, and both players are told") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        Pair s(version, view::operator_menu(bundle, 2, true, true, {.operations = true}).help);
        auto& h = s.h;
        for (int i = 0; i < 5; ++i) h.tick();
        h.selected(s.bob, s.read, {});
        h.selected({});
        // The steps of seen/score with the value that index 16 had after them.
        for (const auto& [command, score] : std::initializer_list<std::pair<const char*, std::optional<int>>>{
                 {"xp add Alice 10 points", 10}, {"xp add Alice 2 levels", {}}, {"xp add Alice -4 points", 6},
                 {"xp add Alice -1000 points", -994}, {"xp set Alice 5 points", {}}}) {
            h.command(command);
            h.tick();
            h.tick();
            server::Wire::PlayerData data;
            data.score = score;
            for (const auto& frames : {h.selected({h.packet("set_entity_data")}), h.selected(s.bob, s.read, {h.packet("set_entity_data")})}) {
                if (!score) require(frames.empty(), command);
                else {
                    require(frames.size() == 1, command);
                    auto packet = protocol::open_packet(frames[0]).value();
                    require(frames[0] == h.wire.player_data(packet.fields.varint().value(), data), command);
                }
            }
        }
    }
}
} // namespace
} // namespace circuit::test::avatar
