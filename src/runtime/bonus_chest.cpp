// SPDX-License-Identifier: AGPL-3.0-only
#include "strict_world.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/bonus_chest.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/physics.hpp>
#include <algorithm>
#include <array>
#include <numeric>
#include <stdexcept>

namespace circuit::runtime {

gameplay::WorldDump with_bonus_chest(const contracts::VersionBundle& bundle, std::uint64_t seed,
                                      const EngineOptions& options, const gameplay::WorldDump& fresh,
                                      std::int64_t creation_seed) {
    gameplay::WorldDump empty{};
    empty.next_entity_id = 1;
    empty.entity_namespace = fresh.entity_namespace;
    empty.game_rules = fresh.game_rules;
    empty.host_rules = fresh.host_rules;
    if (empty.host_rules.hardcore) empty.difficulty = contracts::max_difficulty;
    empty.spawn_monsters = fresh.spawn_monsters;
    empty.spawn_water_ambient = fresh.spawn_water_ambient;
    if (!bundle.rules || bundle.rules->id != contracts::portal_rules || !fresh.entity_namespace ||
        fresh != empty || options.chunk_lifecycle != ChunkLifecycle::live)
        throw std::invalid_argument("bonus chest requires a fresh v15 server world");
    if (!gameplay::has_bonus_loot(options.data.get()))
        throw std::invalid_argument("bonus chest requires a supported minecraft:chests/spawn_bonus_chest table");
    detail::StrictWorld world(bundle, seed, options, &fresh);
    return world.create_bonus_chest(creation_seed);
}

namespace detail {

WorldDump StrictWorld::create_bonus_chest(std::int64_t creation_seed) {
    const auto release = bundle().schema.content_release;
    const auto torch_id = gameplay::registry::find_block(release, "minecraft:torch");
    if (!torch_id) throw std::invalid_argument("missing bonus chest torch");
    const auto torch = BlockState::registered(gameplay::registry::block(*torch_id).default_state);
    const auto center = contracts::chunk_of(overworld_spawn);
    const auto base = contracts::chunk_origin(center);
    std::set<ChunkPos> visited;
    const auto visit = [&](ChunkPos at) {
        if (visited.insert(at).second) set_column_levels(at, {33, 33}, true);
    };
    visit(center);
    gameplay::LevelRandom placement(creation_seed);
    const auto shuffled = [&] {
        std::array<int, 16> offsets{};
        std::iota(offsets.begin(), offsets.end(), 0);
        for (int n = 16; n > 1; --n) std::swap(offsets[n - 1], offsets[placement.next_int(n)]);
        return offsets;
    };
    const auto xs = shuffled();
    const auto zs = shuffled();
    for (int x : xs) for (int z : zs) {
        BlockPos at{base.x + x, world().min_y + world().height - 1, base.z + z};
        if (!contracts::within_border(at)) continue;
        // The first empty block above the surface also covers a water
        // surface and a completely empty column (at the minimum height).
        while (at.y > world().min_y && block(at.relative(contracts::Direction::down)).is_air()) --at.y;
        if (!block(at).is_air()) continue;
        write_block(at, gameplay::blocks::chest());
        create_block_entity(at, BlockType::chest);
        auto loot_seed = placement.next_long();
        if (!loot_seed) loot_seed = 1;
        block_entity(at)->loot = {gameplay::DeferredLoot::Table::spawn_bonus_chest, loot_seed};
        if (at.y > world().min_y) for (const auto direction : contracts::horizontal_directions) {
            const auto lamp = at.relative(direction);
            if (!contracts::within_border(lamp)) continue;
            visit(contracts::chunk_of(lamp));
            if (!block(lamp).is_air()) continue;
            const auto below = gameplay::physics::registry_state_of(block(lamp.relative(contracts::Direction::down)));
            if (below && gameplay::registry::supports_middle(*below, contracts::Direction::up, release))
                write_block(lamp, torch);
        }
        // Keep the real terrain including pending generator ticks. No
        // startup ticket, simulation, or world tick was consumed here.
        for (auto pos : visited) set_column_levels(pos, {}, true);
        // The headers of the empty world do not name the level yet.
        current = headers();
        return dump();
    }
    throw std::invalid_argument("no free bonus chest position in the spawn column");
}

} // namespace detail
} // namespace circuit::runtime
