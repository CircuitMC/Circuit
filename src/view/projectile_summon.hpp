// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/throwable.hpp>
#include <expected>
#include <span>
#include <string_view>

namespace circuit::server { class Wire; }

namespace circuit::view {
[[nodiscard]] std::expected<contracts::SummonEntity, std::string_view> projectile_summon(
    const contracts::VersionBundle&, const server::Wire&, gameplay::SummonedThrow, contracts::DimensionId,
    contracts::Vec3 source, std::span<const std::string_view> coordinates, std::string_view literal);
[[nodiscard]] std::expected<contracts::SummonEntity, std::string_view> crystal_summon(
    const contracts::VersionBundle&, contracts::DimensionId, contracts::Vec3,
    std::span<const std::string_view>, std::string_view);
[[nodiscard]] std::expected<contracts::SummonEntity, std::string_view> exhibit_summon(
        const contracts::VersionBundle& bundle, const server::Wire& wire, std::string_view type,
        contracts::DimensionId level, contracts::Vec3 source, std::span<const std::string_view> coordinates,
        std::string_view literal);
[[nodiscard]] std::expected<contracts::SummonEntity, std::string_view> wall_summon(
        const contracts::VersionBundle& bundle, const server::Wire& wire, std::string_view type,
        contracts::DimensionId level, contracts::Vec3 source, std::span<const std::string_view> coordinates,
        std::string_view literal);
[[nodiscard]] std::expected<contracts::SummonEntity, std::string_view> fang_summon(
    const contracts::VersionBundle&, contracts::DimensionId, contracts::Vec3 origin,
    std::span<const std::string_view> coordinates, std::string_view literal);
[[nodiscard]] std::expected<contracts::SummonEntity, std::string_view> eye_summon(
    const contracts::VersionBundle&, const server::Wire&, contracts::DimensionId, contracts::Vec3 origin,
    std::span<const std::string_view> coordinates, std::string_view literal);

[[nodiscard]] std::expected<contracts::SummonEntity, std::string_view> ominous_item_summon(
    const contracts::VersionBundle&, const server::Wire&, contracts::DimensionId, contracts::Vec3 origin,
    std::span<const std::string_view> coordinates, std::string_view literal);
[[nodiscard]] std::expected<contracts::SummonEntity, std::string_view> dragon_summon(
    const contracts::VersionBundle&, contracts::DimensionId, contracts::Vec3,
    std::span<const std::string_view>, std::string_view);
[[nodiscard]] std::expected<contracts::SummonEntity, std::string_view> cart_summon(
    const contracts::VersionBundle&, const server::Wire&, std::string_view, contracts::DimensionId, contracts::Vec3,
    std::span<const std::string_view>, std::string_view);
} // namespace circuit::view
