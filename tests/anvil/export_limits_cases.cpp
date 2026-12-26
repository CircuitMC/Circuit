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
} // namespace
