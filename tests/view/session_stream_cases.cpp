// SPDX-License-Identifier: AGPL-3.0-only
// What two players who share a world are told, against the recorded streams
// of official servers (seen/sessions).
#include "avatar_fixture.hpp"
#include "presence.hpp"
#include "../../src/view/command_help.hpp"
#include "../../src/view/footsteps.hpp"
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
