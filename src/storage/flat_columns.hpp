// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "columns.hpp"
#include <array>
#include <circuit/protocol/codec.hpp>

namespace circuit::storage::detail {

// The overworld template comes from the index. Only version 6 uses a
// positional generator, pinned to a specific algorithm and seed.
class FlatRows {
public:
    static std::expected<FlatRows, std::string> resolve(const Checkpoint&, const FlatColumns&);
    enum class Kind : std::uint8_t { rows = 3, platform = 4, tree = 5, grove = 6 };
    static std::expected<FlatRows, std::string> read(protocol::Reader&, const Checkpoint&, Kind kind = Kind::rows);
    [[nodiscard]] Kind kind() const noexcept {
        if (platform_) return Kind::platform;
        if (grove_) return Kind::grove;
        return tree_.empty() ? Kind::rows : Kind::tree;
    }
    void write(protocol::Writer&) const;

    [[nodiscard]] bool ordered(const gameplay::LevelDump& level) const;
    [[nodiscard]] bool matches(const gameplay::LevelDump& column, std::size_t count) const;
    Status restore(gameplay::LevelDump& level, const std::vector<gameplay::LevelDump::Chunk>& records,
                   ColumnIndex& owners) const;

private:
    struct Platform {
        static constexpr std::int32_t first = -8, last = 24, center = 8;
        std::int32_t y;
        std::uint32_t stone, cobblestone;

        static std::optional<Platform> resolve(const contracts::VersionBundle& bundle);
        [[nodiscard]] std::array<std::int32_t, 9> fields() const;
        template<class Visit> bool visit(contracts::ChunkPos chunk, Visit emit) const;
    };
    struct Grove {
        std::uint64_t seed;
        std::uint8_t algorithm;
        std::array<std::uint8_t, 7> fields;
        std::size_t bound;
        gameplay::FlatGrove generator;
    };
    Status compile_grove(const contracts::VersionBundle&, const gameplay::FlatTree&, std::uint64_t seed);
    std::optional<Grove> grove_;
    std::optional<Platform> platform_;
    [[nodiscard]] bool fits(std::size_t count) const;
    contracts::Tick now_{};
    std::int32_t min_y_{};
    std::vector<gameplay::BlockState> rows_;
    gameplay::FlatDecorations tree_;
    std::size_t cells_{};
};

} // namespace circuit::storage::detail
