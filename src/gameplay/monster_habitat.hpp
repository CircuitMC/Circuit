// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "spawn_population.hpp"
#include <circuit/gameplay/context.hpp>
#include <optional>
#include <span>
#include <string_view>

namespace circuit::gameplay::spawning {

// A single open cage attempt with normal difficulty and clear space
// succeeds about once in twenty trials. Keep the draw separate from
// brightness, so daylight cannot become an implicit rejection.
inline bool ghast_attempt(RuleContext& ctx) { return ctx.random_int(20) == 0; }

// Unsupported monsters keep their weight in the draw.
struct Habitat {
    int total{}, zombie{}, drowned{};
    bool river{};
    int stray{}, bogged{}, husk{};
    // The swamp's second slime entry has a different pack size.
    int infected{5};
    bool lone_slime{};
    [[nodiscard]] bool permits(EntityKind kind) const noexcept {
        if (!total) return false;
        switch (kind) {
        case EntityKind::zombie: return zombie != 0;
        case EntityKind::zombie_villager: return infected > 0;
        case EntityKind::husk: return husk != 0;
        case EntityKind::drowned: return drowned != 0;
        case EntityKind::witch:
        case EntityKind::enderman:
        case EntityKind::slime:
        case EntityKind::spider:
        case EntityKind::creeper:
        case EntityKind::skeleton: return true;
        case EntityKind::stray: return stray != 0;
        case EntityKind::bogged: return bogged != 0;
        default: return false;
        }
    }
    [[nodiscard]] std::optional<EntityKind> draw(int value) const noexcept;
    [[nodiscard]] bool underwater_height(int feet_y, int sea_level) const noexcept {
        return drowned && (river || static_cast<std::int64_t>(feet_y) + 5 < sea_level);
    }
    [[nodiscard]] int underwater_odds() const noexcept { return river ? 15 : 40; }
};
[[nodiscard]] Habitat monsters(std::string_view biome) noexcept;
[[nodiscard]] bool counts_as_monster(const Entity&) noexcept;
[[nodiscard]] bool blocks_monster_spawn(const Entity&) noexcept;
[[nodiscard]] bool patrol_site(RuleContext&, BlockPos feet);
[[nodiscard]] bool monster_floor(BlockState state, std::string_view release);
[[nodiscard]] bool spawn_space(RuleContext&, const physics::Aabb&, bool wet,
                               std::span<const std::uint32_t> avoided = {}, bool allow_lava = false);
[[nodiscard]] bool monster_site(RuleContext&, EntityKind, BlockPos feet, std::span<const physics::Aabb> occupied);
[[nodiscard]] bool slime_chunk(std::uint64_t world, ChunkPos chunk) noexcept;
[[nodiscard]] bool dark_enough(int block, int sky, int darken, int sky_draw, int local_draw) noexcept;

} // namespace circuit::gameplay::spawning
