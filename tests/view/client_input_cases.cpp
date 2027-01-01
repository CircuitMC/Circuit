// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "probe.hpp"
#include "recorded_json.hpp"
#include "../../src/server/refusal.hpp"
#include <regex>

namespace circuit::test::avatar {
namespace {
namespace refusal = server::refusal;
using protocol::Writer;

constexpr Vec3 place{.5, 0, .5};

// One player of the recording. Alice is an operator, bob is not.
std::unique_ptr<Host> enter(const std::string& version, bool operates) {
    auto host = std::make_unique<Host>(("java-" + version).c_str(), portal_rules, nullptr, 0, operates, nullptr, false, 2, false,
        runtime::server_engine_factory(), std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, nullptr, nullptr,
        nullptr, nullptr, [](view::Sessions::Config& config) {
            config.spawn = [](const auto&) { return place; };
            config.difficulty = 2;
        });
    host->join();
    host->tick();
    host->tick();
    (void)host->selected({});
    return host;
}

// The closing reason as the recording shows it. The obfuscated class names
// of the official servers mean nothing and are left out.
std::string reason(const auth::Json& value) {
    for (const auto& row : value.find("got")->items()) {
        if (row.items()[0].as_string() != "disconnect") continue;
        auto text = recorded::shown(row.items()[1]);
        return std::regex_replace(text, std::regex(R"( \([a-z]{1,4}\) was larger)"), " was larger");
    }
    return {};
}

CIRCUIT_TEST("unusual, misplaced and broken play packets end like on official servers") {
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        std::map<std::string, std::unique_ptr<Host>> players;
        replay_probe("join/inputs", version, [&](const std::string& scene, const auth::Json& value) -> std::string {
            const auto who = scene.substr(0, scene.find(' '));
            const auto* packet = value.string("packet");
            // Frames that cannot be read are sent by net_tests, and samples
            // and the lasting connection have tests of their own.
            if (!packet || (who != "alice" && who != "bob")) return "no single packet";
            auto& host = players[who];
            if (!host) host = enter(version, who == "alice");
            auto& h = *host;
            auto sent = recorded::unpacked(*value.string("sent"));
            const auto row = scene.substr(who.size() + 1);
            // The recorded numbers belong to other entities.
            const auto own = h.sessions.find(h.id)->number;
            if (row == "attack self") sent = Writer().varint(own).varint(1).u8(0).take();
            if (row == "attack item") {
                h.tick({SpawnItem{{place.x, place.y, place.z + 2}, {}, {items::stone, 1}, 32767, -32768}});
                const auto bodies = h.selected({h.packet("add_entity")});
                auto shown = protocol::open_packet(bodies.at(0)).value();
                sent = Writer().varint(shown.fields.varint().value()).varint(1).u8(0).take();
            }
            if (row == "interact self") sent = Writer().varint(own).varint(0).varint(0).u8(0).take();
            (void)h.selected({});
            h.input(h.play(*packet).raw(sent).take());
            h.tick();
            h.tick();
            const auto& seen = h.network.delivered(h.id);
            auto got = seen.kicked ? recorded::shown(refusal::component(*seen.kicked)) : std::string{};
            auto wanted = reason(value);
            // These answers depend on nothing else in the world.
            for (const std::string name : {"pong_response", "change_difficulty"}) {
                auto at = h.read;
                for (const auto& body : h.selected(h.id, at, {h.packet(name)}))
                    got += " " + name + " " + recorded::hex(protocol::open_packet(body)->fields.rest());
                for (const auto& item : value.find("got")->items())
                    if (item.items()[0].as_string() == name) wanted += " " + name + " " + item.items()[1].as_string();
            }
            if (seen.kicked || !h.sessions.find(h.id)) host.reset();
            else if (row == "fly all bits" || row.starts_with("mode ")) host.reset();
            else h.calm(row.starts_with("chat") || row.starts_with("command") || row.starts_with("text") ? 1 : 0);
            return got == wanted ? std::string{} : "got " + got + " wanted " + wanted;
        });
    }
}

CIRCUIT_TEST("an operator gets samples of the tick, other players do not") {
    for (const std::string version : {"1.21.4", "1.21.8"}) for (bool operates : {false, true}) {
        const auto host = enter(version, operates);
        auto& h = *host;
        h.sessions.sample_tick({4, 1, 1, 2}, h.out);
        h.input(h.play("debug_sample_subscription").varint(0).take());
        h.tick();
        h.sessions.sample_tick({50'000'000, 1'500'000, 500'000, 48'000'000}, h.out);
        h.out.flush();
        const auto samples = h.selected({h.packet("debug_sample")});
        const auto expected = Writer().varint(h.packet("debug_sample")).varint(4).i64(50'000'000).i64(1'500'000).i64(500'000)
            .i64(48'000'000).varint(0).take();
        require(samples == (operates ? std::vector<Bytes>{expected} : std::vector<Bytes>{}), "four times and the kind");
    }
}

CIRCUIT_TEST("the lock of the difficulty binds the menu and not the command") {
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        const auto host = enter(version, true);
        auto& h = *host;
        const auto sends = [&](std::string_view packet, std::uint8_t value) {
            h.input(h.play(packet).u8(value).take());
            h.tick();
            std::string got;
            for (const auto& body : h.selected({h.packet("change_difficulty")})) got += recorded::hex(protocol::open_packet(body)->fields.rest());
            return got;
        };
        require(sends("lock_difficulty", 1) == "0201" && h.engine->dump().difficulty_locked, "locked, in the world too");
        require(sends("lock_difficulty", 1) == "0201", "told again");
        require(sends("change_difficulty", 3).empty(), "a locked menu");
        h.command("difficulty easy");
        h.tick();
        const auto changed = h.selected({h.packet("change_difficulty")});
        require(changed.size() == 1 && recorded::hex(protocol::open_packet(changed[0])->fields.rest()) == "0101", "the command still works");
        require(sends("lock_difficulty", 0) == "0100" && !h.engine->dump().difficulty_locked && sends("change_difficulty", 3) == "0300", "open again");
    }
}
} // namespace
} // namespace circuit::test::avatar
