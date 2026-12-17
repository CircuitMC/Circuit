// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "columns.hpp"
#include <circuit/protocol/codec.hpp>

namespace circuit::storage::detail {

// One row per overworld Y, starting at the bundle's minimum Y. The index
// stores resolved states so recovery never depends on a live generator.
class FlatRows {
public:
    static std::expected<FlatRows, std::string> resolve(const Checkpoint&, const FlatColumns&);
    static std::expected<FlatRows, std::string> read(protocol::Reader&, const Checkpoint&);
    void write(protocol::Writer&) const;

    [[nodiscard]] bool ordered(const gameplay::LevelDump& level) const;
    [[nodiscard]] bool matches(const gameplay::LevelDump& column, std::size_t count) const;
    Status restore(gameplay::LevelDump& level, const std::vector<gameplay::LevelDump::Chunk>& records,
                   ColumnIndex& owners) const;

private:
    [[nodiscard]] bool fits(std::size_t count) const;
    contracts::Tick now_{};
    std::int32_t min_y_{};
    std::vector<gameplay::BlockState> rows_;
    std::size_t cells_{};
};

} // namespace circuit::storage::detail
