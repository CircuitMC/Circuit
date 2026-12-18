// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/version.hpp>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::gameplay {

// Immutable overworld biome source. Entries are local palette indices, not
// network identifiers. One cell covers 4 by 4 by 4 blocks. Each section
// holds 64 cells in Y, Z, X order, from the bottom of the column upwards.
class BiomeField {
public:
    using Cells = std::vector<std::uint8_t>;
    using Sample = std::function<Cells(contracts::ChunkPos)>;
    using Handle = std::shared_ptr<const BiomeField>;

    // The caller resolves every name against the selected release.
    [[nodiscard]] static std::expected<Handle, std::string> create(
        const contracts::VersionBundle& bundle, std::uint64_t seed, std::span<const std::string> names, Sample sample);
    [[nodiscard]] bool matches(const contracts::VersionBundle& bundle, std::uint64_t seed) const noexcept;
    [[nodiscard]] std::span<const std::string> palette() const noexcept { return names_; }
    [[nodiscard]] std::string_view release() const noexcept { return version_; }
    [[nodiscard]] Cells column(contracts::ChunkPos pos) const;

private:
    BiomeField() = default;
    std::string version_;
    std::uint64_t seed_{};
    contracts::WorldShape shape_{};
    std::vector<std::string> names_;
    Sample sample_;
};

} // namespace circuit::gameplay
