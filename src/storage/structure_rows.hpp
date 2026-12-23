// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "flat_columns.hpp"

namespace circuit::storage::detail {

// Optional CIRCGEN 19/20 supplement to a complete, ordered flat profile.
// Both entries and failed probes are bounded. An unrecognized column
// simply continues through the ordinary save path without losing NBT.
class StructureRows {
public:
    [[nodiscard]] bool empty() const noexcept { return records_.empty(); }
    [[nodiscard]] std::size_t cells() const noexcept { return cells_; }
    bool bind(const Checkpoint&, const FlatRows&, gameplay::StructureProgram::Handle);
    bool match(const FlatRows&, const gameplay::LevelDump&, std::size_t count);
    void reduce(gameplay::PendingStructures&);
    void write(protocol::Writer&) const;
    Status read(protocol::Reader&);
    std::expected<StructureCells, std::string> restore(const StructureLoader&, const FlatRows&,
        Checkpoint&, std::vector<gameplay::LevelDump::Chunk>&);

private:
    struct Record {
        bool stage{};
        std::string digest;
    };
    static constexpr std::size_t limit = 2048, max_bytes = 64u << 20, max_cells = 1u << 20;
    std::size_t attempts_{}, bytes_{}, cells_{};
    const contracts::VersionBundle* bundle_{};
    gameplay::StructureProgram::Handle source_;
    gameplay::StructureOrigins origins_;
    std::string identity_;
    std::map<contracts::ChunkPos, Record> records_;
};
} // namespace circuit::storage::detail
