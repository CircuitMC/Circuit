// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/command_storage.hpp>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::gameplay {

// generate_features is global. An explicit list only controls the
// Overworld flat generator, even when structure placement is disabled.
// Legacy layered worlds have an explicit empty list. Empty worlds keep
// their existing VoidPreset flag to distinguish omission from emptiness.
struct StructureSettings {
    static constexpr std::size_t max_sets = 512;

    bool generate{};
    bool inherit_flat{};
    std::vector<std::string> flat_sets{};
    bool scalar{}; // A single holder may be a string or a one-element list.

    [[nodiscard]] bool customized() const noexcept { return generate || inherit_flat || !flat_sets.empty() || scalar; }
    [[nodiscard]] bool valid() const {
        if (flat_sets.size() > max_sets || (inherit_flat && !flat_sets.empty()) ||
            (scalar && flat_sets.size() != 1)) return false;
        std::set<std::string_view> seen;
        for (const auto& id : flat_sets)
            if (!contracts::valid_storage_id(id) || !seen.insert(id).second) return false;
        return true;
    }
    bool operator==(const StructureSettings&) const = default;
};

} // namespace circuit::gameplay
