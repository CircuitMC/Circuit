// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/biome_population.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <span>
#include <vector>

namespace circuit::gameplay::spawning {

// The world limit uses the union of player squares. The local count
// uses distance to the center of the chunk containing each actor.
[[nodiscard]] std::size_t population_limit(std::span<const Presence> players, std::size_t per_player);
[[nodiscard]] bool natural_range(std::span<const Presence> players, BlockPos spawn, Vec3 feet);
// The same inside the world border.
[[nodiscard]] bool natural_range(const RuleContext& ctx, std::span<const Presence> players, BlockPos spawn, Vec3 feet);

// Density is independent of the category cap. A neighbouring species
// contributes the charge at its own location, even across biome borders.
class Potential {
    struct Point {
        BlockPos cell;
        double charge;
    };
    std::vector<Point> sources_;
public:
    void add(BlockPos cell, double charge);
    [[nodiscard]] bool permits(BlockPos cell, const BiomePopulation::Cost&) const;
    void observe(RuleContext&, const Entity&);
    [[nodiscard]] bool reserve(BlockPos cell, EntityKind kind, const BiomePopulation* table);
};

[[nodiscard]] const BiomePopulation::Group* choose(RuleContext&, const BiomePopulation::Pool&);
[[nodiscard]] int group_attempts(RuleContext&, const BiomePopulation::Group&);

class Census {
public:
    Census(std::span<const Presence> players, std::size_t per_player)
        : players_(players), per_player_(per_player), limit_(population_limit(players, per_player)), local_(players.size()) {}
    [[nodiscard]] bool full() const noexcept { return population_ >= limit_; }
    [[nodiscard]] bool open(ChunkPos chunk) const {
        for (std::size_t i = 0; i < players_.size(); ++i)
            if (local_[i] < per_player_ && player_near(players_.subspan(i, 1), chunk)) return true;
        return false;
    }
    void add(ChunkPos chunk) {
        ++population_;
        for (std::size_t i = 0; i < players_.size(); ++i)
            if (player_near(players_.subspan(i, 1), chunk)) ++local_[i];
    }
    std::vector<physics::Aabb> occupied;
    Potential potential;
private:
    std::span<const Presence> players_;
    std::size_t per_player_, limit_, population_{};
    std::vector<std::size_t> local_;
};

} // namespace circuit::gameplay::spawning
