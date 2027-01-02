// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "precipitation.hpp"
#include <circuit/gameplay/player.hpp>
#include <algorithm>

namespace circuit::gameplay::player {
template<class Read>
bool exposed_to_rain(const contracts::VersionBundle& bundle, contracts::DimensionId level,
                     contracts::Vec3 feet, player::Stance pose, const Read& read, std::string_view biome, int sea_level,
                     const BiomeWeather* weather = nullptr) {
    if (level != contracts::DimensionId::overworld) return false;
    if (bundle.rules->id == contracts::portal_rules &&
        detail::climate::form(biome, contracts::block_of(feet), sea_level, weather) != detail::climate::Form::rain)
        return false;
    const auto shape = bundle.shape(level);
    auto cell = contracts::block_of({feet.x, body(feet, pose).max_y, feet.z});
    cell.y = std::max(cell.y, shape.min_y);
    for (; cell.y < shape.min_y + shape.height; ++cell.y) {
        const auto b = read(cell);
        if (b.is_air()) continue;
        if (b == BlockState::unloaded_sentinel() || b.is(BlockType::water) || is_lava(b) || waterlogged_block(b) ||
            !physics::collision_boxes(b, bundle.schema.content_release).empty()) return false;
    }
    return true;
}
} // namespace circuit::gameplay::player
