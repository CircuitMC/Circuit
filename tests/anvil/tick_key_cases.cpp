// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/server/anvil.hpp>
#include <cstdlib>
#include <filesystem>

namespace {
using namespace circuit::test;
namespace fs = std::filesystem;

CIRCUIT_TEST("reserved precise scheduled targets cannot be exported under another name") {
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.4", portal_rules);
    WorldDump state;
    auto& l = state.level(DimensionId::overworld);
    l.chunks.push_back({{}, 1, ChunkLevel::unloaded});
    l.blocks.emplace_back(BlockPos{}, registry_block("oak_leaves").raw());
    l.ticks.push_back({TickList::block, {{}, BlockType::other, 9, 0, 0, registry_tick_target(registry_block("sand"))}});
    l.next_suborder = 1;
    auto root = (fs::temp_directory_path() / "circuit-target-XXXXXX").string();
    require(::mkdtemp(root.data()) != nullptr, "create temporary root");
    const auto output = fs::path(root) / "refused";
    const auto read = circuit::server::anvil::import_world(root, bundle, {.entity_namespace = circuit::entity::Uuid{1, 2},
                                                                        .read_tick_targets = true});
    require(!read && read.error().contains("precise scheduled target import"), "no silent downgrade of an explicit request");
    const auto result = circuit::server::anvil::export_world(state, bundle, output);
    const bool empty = fs::is_empty(root);
    fs::remove_all(root);
    require(!result && result.error().contains("scheduled target") && empty, "refuse before publishing the wrong block");
}
} // namespace
