// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "functions.hpp"

namespace circuit::server {

class StructureSearch {
public:
    // An empty label means that the requested name or tag is unavailable.
    // A nonempty label with no answer means the search found no start.
    struct Result {
        std::string label{};
        std::optional<StructureAnswer> answer{};
    };

    std::expected<Result, std::string> run(const CommandSource& source, contracts::DimensionId level,
                                           contracts::BlockPos origin, const std::string& name);

private:
    std::size_t scans_{1u << 20};
    std::size_t requests_{64};
};

// The types behind a name or a tag, as a set of gameplay::places. None for a
// name or a tag that does not exist.
std::optional<std::uint32_t> place_types(const data::DataPacks* packs, std::int32_t protocol, std::string_view id, bool tag);
// The nearest point of interest within 256 blocks.
std::expected<StructureSearch::Result, std::string> find_place(const CommandSource& source, contracts::DimensionId level,
                                                               contracts::BlockPos origin, const std::string& name);

} // namespace circuit::server
