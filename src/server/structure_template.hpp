// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/version.hpp>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::server {
enum class TemplateRotation { none, clockwise_90, clockwise_180, counterclockwise_90 };
enum class TemplateMirror { none, left_right, front_back };

// The declared size includes cells that must not be overwritten. Keep
// it separately from the writes for preflighting the full range.
struct PreparedTemplate {
    const contracts::BlockPos size;
    [[nodiscard]] std::size_t cell_count() const noexcept { return blocks_.size(); }

    [[nodiscard]] std::optional<contracts::BlockPos> far_corner(
        const contracts::VersionBundle&, contracts::DimensionId, contracts::BlockPos origin,
        TemplateRotation, TemplateMirror) const noexcept;
    [[nodiscard]] std::expected<std::vector<contracts::SetBlock>, std::string> place(
        const contracts::VersionBundle&, contracts::DimensionId, contracts::BlockPos origin,
        TemplateRotation, TemplateMirror) const;

private:
    struct Block {
        contracts::BlockPos offset;
        std::uint32_t state, quarter_turn;
    };
    PreparedTemplate(contracts::BlockPos extent, std::int32_t version) : size(extent), version_(version) {}
    std::int32_t version_;
    std::vector<Block> blocks_;
    friend std::expected<PreparedTemplate, std::string> prepare_template(
        const contracts::VersionBundle&, std::string_view);
};

[[nodiscard]] std::expected<PreparedTemplate, std::string> prepare_template(
    const contracts::VersionBundle& bundle, std::string_view compressed);

// A structure from the selected external pack. Validate the entire single
// palette, extent and position list before returning any ordered writes.
// The caller owns permission checks, loaded-column checks and admission.
[[nodiscard]] std::expected<std::vector<contracts::SetBlock>, std::string> place_template(
    const contracts::VersionBundle& bundle, std::string_view compressed, contracts::DimensionId level,
    contracts::BlockPos origin, TemplateRotation rotation = TemplateRotation::none,
    TemplateMirror mirror = TemplateMirror::none);
} // namespace circuit::server
