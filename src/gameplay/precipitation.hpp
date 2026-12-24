// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <optional>

namespace circuit::gameplay::detail::climate {
enum class Form { none, rain, snow };
[[nodiscard]] Form form(std::string_view biome, BlockPos pos, int sea_level, const BiomeWeather* weather = nullptr);
[[nodiscard]] Form form(RuleContext& ctx, BlockPos sample, BlockPos pos);
[[nodiscard]] std::optional<int> surface(RuleContext& ctx, BlockPos pos);
[[nodiscard]] bool rain_at(RuleContext& ctx, BlockPos pos);
void check(RuleContext& ctx, ChunkPos chunk, std::uint32_t pick);
} // namespace circuit::gameplay::detail::climate
