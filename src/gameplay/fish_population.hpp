// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace circuit::gameplay::spawning {

struct FishHabitat {
    int cod{}, salmon{}, tropical{}, puffer{};
    bool cave{};
    [[nodiscard]] int total() const noexcept { return cod + salmon + tropical + puffer; }
    [[nodiscard]] bool admits(std::int32_t feet, std::int32_t sea) const noexcept {
        return total() && (cave || (feet <= sea && static_cast<std::int64_t>(feet) + 13 >= sea));
    }
    [[nodiscard]] bool permits(EntityKind) const noexcept;
    [[nodiscard]] std::optional<EntityKind> draw(int) const noexcept;
};

[[nodiscard]] FishHabitat fish_habitat(std::string_view biome) noexcept;
[[nodiscard]] bool counts_as_water_ambient(const Entity&) noexcept;
// Supply layers only for a flat source without spatial population tables,
// when all ticking columns still share the same undecorated rows.
void spawn_fish(RuleContext&, BlockPos spawn, std::int32_t sea, std::vector<ChunkPos> ticking,
                std::span<const BlockState> layers = {});

} // namespace circuit::gameplay::spawning
