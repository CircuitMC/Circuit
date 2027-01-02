// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/terrain.hpp>
#include <array>
#include <bit>
#include <cstdint>
#include <span>
#include <vector>

namespace circuit::gameplay {

// A generated column that never changes. Most planes below the surface and all
// above the canopy are uniform and take one entry; a mixed plane stays literal,
// including its air. A reader takes single cells or planes out of it.
class PackedColumn {
public:
    using MaterialId = Terrain::MaterialId;
    static constexpr std::size_t plane = 16 * 16;

    PackedColumn(const Terrain::Cells& cells, const Terrain::FluidUpdates& updates);

    [[nodiscard]] std::size_t height() const noexcept { return height_; }
    // The number of planes up to the highest one with more than ordinary air.
    [[nodiscard]] int top() const noexcept { return top_; }
    [[nodiscard]] const Terrain::FluidUpdates& updates() const noexcept { return updates_; }
    [[nodiscard]] std::size_t bytes() const noexcept;

    [[nodiscard]] MaterialId at(std::size_t cell) const noexcept {
        const auto y = cell / plane;
        const auto i = start(y) + (uniform(y) ? 0 : cell % plane);
        return words_.empty() ? bytes_[i] : words_[i];
    }
    [[nodiscard]] bool uniform(std::size_t y) const noexcept { return uniform_[y / 64] >> (y % 64) & 1; }
    void copy_plane(std::size_t y, MaterialId* out) const;
    [[nodiscard]] Terrain::Cells unpack() const;

private:
    // Where the entries of a plane begin.
    [[nodiscard]] std::size_t start(std::size_t y) const noexcept {
        const auto below = before_[y / 64] + static_cast<std::size_t>(std::popcount(uniform_[y / 64] & ((std::uint64_t{1} << (y % 64)) - 1)));
        return y * plane - below * (plane - 1);
    }

    std::array<std::uint64_t, 6> uniform_{};
    std::array<std::uint16_t, 6> before_{}; // the uniform planes below each word
    std::size_t height_;
    std::vector<std::uint8_t> bytes_;
    Terrain::Cells words_;
    Terrain::FluidUpdates updates_;
    int top_{};
};

} // namespace circuit::gameplay
