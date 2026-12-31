// SPDX-License-Identifier: AGPL-3.0-only
// What the Anvil format cannot hold stops an export; it is never cut to fit.
#include "column_fixture.hpp"
#include "nested_fixture.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/server/anvil.hpp>
#include <format>

namespace {
using namespace circuit::test;
namespace anvil = circuit::server::anvil;
namespace nbt = circuit::protocol::nbt;
namespace fixture = circuit::test::column_fixture;
namespace fs = std::filesystem;
using circuit::gameplay::BlockEntity;
using fixture::Tag;
constexpr circuit::entity::Uuid realm{901, 17};
constexpr BlockPos place{3, -60, 5};

struct Case {
    const VersionBundle& bundle;
    fixture::Directory temp{};
    WorldDump state{};
    explicit Case(const char* version) : bundle(**BundleRegistry::select_for_replay(version, portal_rules)) {
        state.entity_namespace = realm;
        state.next_entity_id = 1;
        state.level(DimensionId::overworld).chunks.push_back({.pos = {0, 0}});
    }
    void put(BlockState block, BlockEntity content) {
        auto& level = state.level(DimensionId::overworld);
        level.blocks = {{place, block.raw()}};
        level.block_entities = {{place, std::move(content)}};
        level.next_block_entity_order = 1;
    }
    std::expected<anvil::ExportReport, std::string> save(const fs::path& target) const {
        return anvil::export_world(state, bundle, target, {.expected_entity_namespace = realm});
    }
    anvil::ImportResult load(const fs::path& target) const {
        auto read = anvil::import_world(target, bundle, {.entity_namespace = realm});
        require(read.has_value(), read ? "" : read.error());
        return std::move(*read);
    }
};

CIRCUIT_TEST("map export rejects overlapping files and maps the engines cannot restore") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Case c(version);
        const auto target = c.temp.root / "world";
        const auto refuse = [&] {
            const auto result = c.save(target);
            require(!result && result.error().contains("map"), "refuse invalid map data");
            require(!fs::exists(target) && !fs::exists(target.string() + ".partial"), "no partial world");
        };
        c.state.last_map_id = -2;
        refuse();
        c.state.last_map_id = 5;
        auto& maps = c.state.maps;
        maps.emplace_back().id = -1;
        refuse();
        maps.front().id = 6;
        refuse();
        maps.front().id = 3;
        maps.emplace_back().id = 3;
        refuse();
        maps.pop_back();
        auto& map = maps.front();
        map.scale = 5;
        refuse();
        map.scale = 4;
        map.dimension = static_cast<DimensionId>(255);
        refuse();
        map.dimension = DimensionId::the_end;
        map.colors.pop_back();
        refuse();
        map.colors.push_back(42);
        require(c.save(target).has_value(), "unused ids are allowed");
        const auto back = c.load(target);
        require(back.state.last_map_id == 5 && back.state.maps == maps, "the id counter can lead the last map");
    }
}

CIRCUIT_TEST("a furnace time beyond a short refuses the export and names the furnace") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"})
        for (const auto field : {&BlockEntity::cook_time, &BlockEntity::cook_total, &BlockEntity::lit_time, &BlockEntity::lit_total}) {
            Case c(version);
            BlockEntity box{BlockType::furnace, 0, std::vector<ItemStack>(3), 0};
            const auto block = blocks::furnace(blocks::FurnaceKind::furnace, Direction::north);
            box.*field = 32767;
            c.put(block, box);
            const auto target = c.temp.root / "largest";
            const auto written = c.save(target);
            require(written.has_value(), written ? "" : written.error());
            const auto read = c.load(target);
            require(read.state.overworld().block_entities.front().second.*field == 32767, "the largest time");
            box.*field = 32768;
            c.put(block, box);
            const auto refused = c.save(c.temp.root / "beyond");
            require(!refused && refused.error().contains("3 -60 5") && refused.error().contains("32768"),
                    refused ? "a time that does not fit" : refused.error());
            require(!fs::exists(c.temp.root / "beyond") && !fs::exists(c.temp.root / "beyond.partial"), "nothing is left behind");
        }
}

CIRCUIT_TEST("large uninterpreted block entity data survives Anvil and damaged data refuses the export") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Case c(version);
        const auto id = circuit::gameplay::registry::find_block(c.bundle.schema.content_release, "spawner").value();
        const auto block = BlockState::registered(circuit::gameplay::registry::block(id).default_state);
        auto data = Tag::compound();
        data.set("id", Tag::string("minecraft:mob_spawner"));
        // More than the 2 MiB that a client takes at once.
        data.set("demo", Tag::long_array(std::vector<std::int64_t>(400'000, 0x0123456789abcdef)));
        circuit::protocol::Writer w;
        nbt::write_network(w, nbt::canonical(data));
        BlockEntity box{BlockType::other, 0, {}, 0};
        box.saved = Blob(w.take());
        c.put(block, box);
        const auto target = c.temp.root / "large";
        const auto written = c.save(target);
        require(written.has_value(), written ? "" : written.error());
        const auto read = c.load(target);
        const auto& records = read.state.overworld().block_entities;
        require(records.size() == 1 && records.front().second.saved == box.saved, "every byte");

        box.saved = Blob({std::byte{10}, std::byte{99}});
        c.put(block, box);
        const auto refused = c.save(c.temp.root / "damaged");
        require(!refused && refused.error().contains("3 -60 5"), refused ? "no defaults in place of data" : refused.error());
        require(!fs::exists(c.temp.root / "damaged.partial"), "nothing is left behind");
        // A block that a player placed has no data yet.
        box.saved = {};
        c.put(block, box);
        require(c.save(c.temp.root / "placed").has_value(), "the defaults of a placed block");
    }
}

CIRCUIT_TEST("an export destination may end with a separator") {
    Case c("java-1.21.8");
    for (const auto* name : {"plain", "slash/", "slashes//", "dot/.", "new/deeper/"}) {
        const auto target = c.temp.root / name;
        const auto written = c.save(target);
        require(written.has_value(), written ? "" : std::format("{}: {}", name, written.error()));
        require(fs::exists(target / "level.dat"), name);
        require(!c.save(target), "it exists now");
        require(fs::exists(target / "level.dat"), "a refusal leaves it alone");
    }
    std::size_t count = 0;
    for (const auto& entry : fs::directory_iterator(c.temp.root)) {
        require(!entry.path().filename().string().contains("partial"), "no staging directory stays");
        ++count;
    }
    require(count == 5, "one directory each");
    for (const auto& [given, expected] : {std::pair{"a/b/", "a/b"}, {"a/b", "a/b"}, {"a//", "a"}, {"/", "/"}, {".", "."}, {"./", "."}, {"a/./", "a"}})
        require(anvil::export_destination(given) == expected, given);
}
} // namespace
