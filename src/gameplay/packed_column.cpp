// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/packed_column.hpp>
#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace circuit::gameplay {

PackedColumn::PackedColumn(const Terrain::Cells& cells, const Terrain::FluidUpdates& updates)
    : height_(cells.size() / plane), updates_(updates) {
    if (height_ > uniform_.size() * 64 || cells.size() % plane) throw std::invalid_argument("column of an unknown height");
    std::size_t count{};
    MaterialId bits{};
    for (std::size_t y = 0; y < height_; ++y) {
        const auto* row = cells.data() + y * plane;
        if (y % 64 == 0) before_[y / 64] = static_cast<std::uint16_t>(count);
        const bool same = std::memcmp(row, row + 1, (plane - 1) * sizeof(MaterialId)) == 0;
        uniform_[y / 64] |= std::uint64_t{same} << (y % 64);
        count += same;
        if (!same || *row) top_ = static_cast<int>(y) + 1;
        for (std::size_t i = 0; i < plane; ++i) bits |= row[i];
    }
    const auto pack = [&](auto& result) {
        result.reserve(cells.size() - count * (plane - 1));
        for (std::size_t y = 0; y < height(); ++y) {
            const auto row = cells.begin() + static_cast<std::ptrdiff_t>(y * plane);
            result.insert(result.end(), row, row + (uniform(y) ? 1 : plane));
        }
    };
    if (bits < 256) pack(bytes_);
    else pack(words_);
}

std::size_t PackedColumn::bytes() const noexcept {
    return sizeof(PackedColumn) + bytes_.capacity() +
           words_.capacity() * sizeof(MaterialId) + updates_.capacity() * sizeof(Terrain::FluidUpdate);
}

void PackedColumn::copy_plane(std::size_t y, MaterialId* out) const {
    const auto copy = [&](const auto* from) {
        if (uniform(y)) std::fill_n(out, plane, *from);
        else std::copy_n(from, plane, out);
    };
    if (words_.empty()) copy(bytes_.data() + start(y));
    else copy(words_.data() + start(y));
}

Terrain::Cells PackedColumn::unpack() const {
    Terrain::Cells cells;
    cells.reserve(height() * plane);
    const auto decode = [&](const auto* in) {
        for (std::size_t y = 0; y < height(); ++y) {
            if (uniform(y)) cells.insert(cells.end(), plane, in[start(y)]);
            else cells.insert(cells.end(), in + start(y), in + start(y) + plane);
        }
    };
    if (words_.empty()) decode(bytes_.data());
    else decode(words_.data());
    return cells;
}

} // namespace circuit::gameplay
