// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/flat_columns.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/gameplay/terrain.hpp>
#include <array>

namespace {
using namespace circuit::test;
using namespace circuit::storage;
using namespace circuit::storage::detail;
using circuit::gameplay::Terrain;
constexpr auto primary = DimensionId::overworld;
constexpr circuit::entity::Uuid space_id{45, 922};
const Path root = "/spatial";

Terrain::Handle field(const char* release, std::uint64_t seed = 49, int shift = 0) {
    const auto& bundle = **BundleRegistry::select_for_replay(release, player_rules);
    const std::array materials{std::string("minecraft:stone"), std::string("minecraft:glass")};
    return Terrain::create(bundle, seed, materials, [shift](ChunkPos p) {
        Terrain::Cells cells(384 * 256);
        for (int x = 0; x < 16; ++x)
            for (int z = 0; z < 16; ++z) {
                const int y = 66 + shift + p.x;
                cells[y * 256 + z * 16 + x] = 1 + ((x + 2 * z) % 5 == 0);
            }
        return cells;
    }).value();
}

Checkpoint sample(const char* release) {
    Checkpoint c{release, std::string(player_rules), 49, {}, {}};
    c.state.entity_namespace = space_id;
    c.state.next_entity_id = 1;
    c.state.time = 4;
    c.state.started = 3;
    auto& level = c.state.level(primary);
    level.chunks.push_back({{-1, 0}, 2, ChunkLevel::unloaded, 34, 34, 1, 0});
    level.chunks.push_back({{0, 0}, 4, ChunkLevel::border, 33, 34, 0, 0});
    for (int x = -16; x < 16; ++x)
        for (int z = 0; z < 16; ++z) {
            const auto block = ((x & 15) + 2 * z) % 5 == 0 ? blocks::glass() : blocks::stone();
            level.blocks.emplace_back(BlockPos{x, x < 0 ? 1 : 2, z}, block.raw());
        }
    return c;
}

CIRCUIT_TEST("spatial policies reject mismatched seeds and conflicting terrain and do not affect ordinary recovery") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto c = sample(id);
        FlatColumns policy;
        policy.terrain = field(id, 50);
        require(!FlatRows::resolve(c, policy), "different seed");
        policy.terrain = field(id);
        policy.floor_y = 1;
        require(!FlatRows::resolve(c, policy), "two terrain sources");
        MemoryFilesystem disk;
        {
            WorldDirectory dir(disk, root, id, c.rules_id, space_id);
            require(!dir.recover().value(), "new world");
            dir.checkpoint_columns(c).value();
        }
        WorldDirectory reader(disk, root, id, c.rules_id, space_id);
        bool used{};
        auto result = reader.recover([&](const Checkpoint&) {
            used = true;
            return field(id);
        });
        require(result && *result && (**result).checkpoint == c && !used, "full files require no terrain loader");
    }
}
} // namespace
