// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/gameplay/stance.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/block.hpp>
#include <cstdint>
#include <functional>
#include <optional>

namespace circuit::gameplay {
struct PlayerInventory;
struct GameData;

struct BiomeWeather;

struct TridentUse {
    std::uint8_t riptide{}, loyalty{}, impaling{};
    bool channeling{}, glint{};
};

[[nodiscard]] TridentUse trident_attributes(const contracts::ItemStack&, const GameData*);

// Both starting and releasing use examine the current hand. Riptide
// additionally requires contact with water or rain at the player's body.
[[nodiscard]] std::optional<TridentUse> trident_use(const PlayerInventory&, std::uint8_t slot, const GameData*);
[[nodiscard]] bool trident_wet(const contracts::VersionBundle&, contracts::DimensionId, contracts::Vec3 feet,
                               player::Stance pose, bool raining, std::string_view biome, int sea_level,
                               const std::function<BlockState(contracts::BlockPos)>& block,
                               const BiomeWeather* weather = nullptr);
} // namespace circuit::gameplay
