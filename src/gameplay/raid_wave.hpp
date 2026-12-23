// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "raid.hpp"

namespace circuit::gameplay::detail::raids {
struct Entry {
    EntityKind kind;
    bool riding{};
};
[[nodiscard]] std::vector<Entry> roster(RuleContext&, const Raid&);
} // namespace circuit::gameplay::detail::raids
