// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstdint>
#include <optional>
#include <string>

namespace circuit::server {

// Private feedback travels with the original admission and connection,
// never in a replay or a world snapshot. An unset arm did not return.
struct FunctionReply {
    std::string name{};
    bool conditional{};
    std::optional<std::int32_t> changed{}, unchanged{};
    [[nodiscard]] std::optional<std::int32_t> resolve(std::int32_t count, bool passed) const noexcept {
        if (!conditional) return count;
        return passed ? changed : unchanged;
    }
};

} // namespace circuit::server
