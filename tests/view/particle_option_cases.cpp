// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "probe.hpp"
#include "recorded_json.hpp"
#include "../../src/server/particle_options.hpp"
#include "../../src/view/command_help.hpp"

namespace circuit::test::avatar {
namespace {

// The operator of the recording, alone at its place.
struct Typist {
    Host h;
    explicit Typist(const std::string& version)
        : h(("java-" + version).c_str(), portal_rules, nullptr, 0, true, {}, false, 2, false, runtime::server_engine_factory(),
            std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, {}, {}, {}, {},
            [&](view::Sessions::Config& config) {
                const auto& bundle = **BundleRegistry::select_for_replay("java-" + version, portal_rules);
                config.spawn = [](const auto&) { return Vec3{.5, -60, .5}; };
                config.command_help = view::operator_menu(bundle, 4, true, true, {.effects = true}).help;
            }) {
        h.join();
        h.tick();
        (void)h.selected({});
    }
    // The answers and the particles in the form of the recording.
    std::vector<std::string> type(std::string_view command) {
        h.command(command);
        h.tick();
        std::vector<std::string> got;
        for (const auto& body : h.selected({h.packet("system_chat"), h.packet("level_particles")})) {
            auto fields = protocol::open_packet(body)->fields;
            if (protocol::open_packet(body)->id == h.packet("level_particles")) got.push_back("level_particles " + recorded::hex(fields.rest()));
            else got.push_back(recorded::shown(protocol::nbt::read_network(fields).value()));
        }
        h.calm();
        return got;
    }
};

CIRCUIT_TEST("particles with options match the recorded packets and answers") {
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        Typist alice(version);
        replay_probe("seen/particles", version, [&](const std::string& scene, const auth::Json& value) {
            std::vector<std::string> wanted;
            for (const auto& row : value.find("got")->items()) {
                const auto& name = row.items()[0].as_string();
                const auto& fields = row.items()[1];
                if (name == "level_particles") wanted.push_back("level_particles " + fields.as_string());
                // What the console did before the first case is also shown to an operator.
                if (name == "system_chat" && (!fields.items()[0].string("translate") || *fields.items()[0].string("translate") != "chat.type.admin"))
                    wanted.push_back(recorded::shown(fields.items()[0]));
            }
            const auto got = alice.type("particle " + scene);
            return got == wanted ? std::string{} : recorded::joined(got, "got ", "") + " wanted " + recorded::joined(wanted, "", "");
        });
    }
}

CIRCUIT_TEST("particle options may contain spaces, and only known kinds take them") {
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        Typist alice(version);
        const auto tight = alice.type("particle dust{color:[1.0,0.5,0.25],scale:1.0} 1 -59 1 0 0 0 1 3 normal @a");
        const auto wide = alice.type("particle dust{ color: [1.0, 0.5, 0.25], scale: 1.0 } 1 -59 1 0 0 0 1 3 normal @a");
        require(tight.size() == 2 && tight == wide, "spaces inside the options do not end them");
        const auto protocol = version == "1.21.8" ? 772 : 769;
        namespace options = server::particle_options;
        require(options::type(protocol, "minecraft:block") == 1 && !options::type(protocol, "minecraft:flame") && !options::type(protocol, "block") &&
                options::type(protocol, "minecraft:tinted_leaves").has_value() == (protocol == 772), "kinds with options");
    }
}
} // namespace
} // namespace circuit::test::avatar
