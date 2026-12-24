// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/protocol/framing.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/server/anvil.hpp>
#include <filesystem>
#include <fstream>

namespace {
using namespace circuit::test;
namespace protocol = circuit::protocol;
namespace anvil = circuit::server::anvil;
namespace fs = std::filesystem;
using protocol::nbt::Tag;

struct BarWorld {
    fs::path root;
    BarWorld() {
        auto pattern = (fs::temp_directory_path() / "circuit-bars-XXXXXX").string();
        require(::mkdtemp(pattern.data()) != nullptr, "create isolated Anvil world");
        root = pattern;
    }
    ~BarWorld() {
        std::error_code error;
        fs::remove_all(root, error);
    }
};

CIRCUIT_TEST("Anvil preserves visible and hidden global boss bars and rejects unsupported components") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto& old = **BundleRegistry::select_for_replay(id, player_rules);
        constexpr circuit::entity::Uuid ns{13, 33};
        BarWorld temp;
        const auto save = [&](Tag events) {
            auto data = Tag::compound();
            data.set("DataVersion", Tag::int_(bundle.data_version));
            data.set("CustomBossEvents", std::move(events));
            auto root = Tag::compound();
            root.set("Data", std::move(data));
            protocol::Writer writer;
            protocol::nbt::write_named(writer, "", root);
            const auto bytes = protocol::deflate_bytes(writer.bytes());
            std::ofstream stream(temp.root / "level.dat", std::ios::binary);
            stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            require(stream.flush().good(), "write synthetic level");
        };
        const auto read = [&](auto& rules) {
            return anvil::import_world(temp.root, rules, {.unsupported = anvil::Unsupported::substitute, .entity_namespace = ns});
        };
        save(Tag::compound());
        require(read(bundle).has_value(), "empty compound is equivalent to no custom bars");
        auto bars = Tag::compound();
        bars.set("a:dormant", Tag::compound()).set("Visible", Tag::byte(0));
        for (auto tag : {bars, Tag::int_(0)}) {
            save(tag);
            const auto failed = read(bundle);
            require(failed && failed->report.unsupported.at("boss bars") == 1 && failed->state.bossbars.image().entries.empty() &&
                    !anvil::import_world(temp.root, bundle, {.entity_namespace = ns}), "no hidden or malformed state ignored");
            require(read(old).has_value(), "preserve historical conversion rules");
        }
        WorldDump world;
        world.entity_namespace = ns;
        world.next_entity_id = 1;
        world.level(DimensionId::overworld).chunks.push_back({.pos = {0, 0}});
        BossBar bar;
        bar.name = {"hidden \"title\"\n", "#BA55DF", 17, 1};
        bar.value = 73;
        bar.maximum = 81;
        bar.visible = false;
        bar.color = BossColor::purple;
        bar.overlay = BossOverlay::notched_12;
        bar.darken_screen = bar.play_music = bar.create_fog = true;
        bar.players = {{1, 2}, {UINT64_MAX, 0x8000000000000000ULL}};
        BossBar plain;
        plain.name.text = "Simple";
        world.bossbars = BossSnapshot({{{"a:dormant", bar}, {"demo:plain", plain}}});
        const auto output = temp.root / "out";
        const auto failed = anvil::export_world(world, old, output, {.expected_entity_namespace = ns});
        require(!failed && failed.error().contains("boss bars") && !fs::exists(output), "no partial legacy output");
        const auto written = anvil::export_world(world, bundle, output, {.expected_entity_namespace = ns});
        require(written.has_value(), "v15 saves global bars");
        const auto back = anvil::import_world(output, bundle, {.entity_namespace = ns});
        require(back && back->state.bossbars == world.bossbars, "title style, dormant membership and default fields");
    }
}
} // namespace
