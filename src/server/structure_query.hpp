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

} // namespace circuit::server
