// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
constexpr auto level = DimensionId::overworld;
constexpr ChunkKey left{level, {0, 0}}, right{level, {1, 0}};
constexpr BlockPos lamp{15, 15, 8}, near{16, 16, 8}, roof{16, 17, 8};

struct Scene {
    std::unique_ptr<runtime::Engine> server, oracle;
    Admissions admit;
    explicit Scene(const VersionBundle& b)
        : server(runtime::server_engine_factory()(b, 1, {}, nullptr)),
          oracle(circuit::oracle::oracle_engine_factory()(b, 1, {}, nullptr)) {}

    void step(std::vector<CommandBody> batch = {}) {
        const auto input = admit(std::move(batch));
        server->advance(input);
        oracle->advance(input);
        require(server->dump() == oracle->dump() && server->changes() == oracle->changes() &&
                server->events() == oracle->events() && server->persistence() == oracle->persistence(), "light inputs");
    }

    void check(ChunkKey key, BlockPos pos, int brightness) {
        const auto got = server->column(key).value();
        const auto reference = oracle->column(key).value();
        require(got.light_tick && got.light_tick == reference.light_tick && got.light == reference.light, "all sky and block nibbles");
        require(server->column(key)->light == got.light, "repeated reads");
        const auto sample = server->light(level, pos);
        require(sample == oracle->light(level, pos) && sample.first == brightness, "independent light sample");
    }
};

CIRCUIT_TEST("retained light propagates through section and column borders after skipped reads") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Scene scene(**BundleRegistry::select_for_simulation(id));
        const auto glow = registry_block("glowstone");
        scene.step({ticket(1, left.pos, 0)});
        scene.step({place(lamp, glow), place(roof, blocks::stone())});
        const auto old = scene.server->column(right).value();
        scene.check(right, near, 0);
        scene.step();
        scene.check(right, near, 13);
        require(scene.server->light(level, near).second < 15, "roof shades the direct sky");
        scene.step({place(lamp, blocks::stone()), place(lamp, glow), place(roof, blocks::air())});
        scene.step({place(lamp, blocks::air())});
        scene.step();
        scene.check(right, near, 0);
        require(old.light == scene.server->column(right)->light, "return to unobstructed light");
        scene.step({place(lamp, glow)});
        scene.step({place(lamp, blocks::air())});
        scene.check(right, near, 13);
        require(old.light != scene.server->column(right)->light, "saved snapshot is immutable");
    }
}

CIRCUIT_TEST("retained light drops a departing halo and joins its saved last edit on reload") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Scene scene(**BundleRegistry::select_for_simulation(id));
        const auto glow = registry_block("glowstone");
        // A radius-zero ticket loads a two-column border. The second
        // ticket retains x=1 and lets x=0 leave with its final edits.
        scene.step({ticket(1, left.pos, 0), ticket(2, {3, 0}, 0)});
        scene.step({place(lamp, glow)});
        scene.step();
        scene.check(right, near, 13);
        constexpr BlockPos higher{15, 16, 8};
        scene.step({place(lamp, blocks::air()), place(higher, glow), RemoveTicket{1}});
        require(!scene.server->column(left), "source is saved");
        scene.step();
        scene.check(right, near, 0);
        scene.step({ticket(3, left.pos, 0)});
        require(!scene.server->column(left)->light_tick, "generation has no previous sample");
        scene.step();
        scene.check(right, near, 14);
        scene.check(left, higher, 15);
    }
}
} // namespace
