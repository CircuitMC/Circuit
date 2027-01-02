// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>
#include <optional>
#include <string>
#include <vector>

namespace circuit::view::command_feedback {
// What the reply of a world operation needs from the time it was admitted:
// the receipt arrives without an engine.
struct OperationLabels {
    std::vector<protocol::nbt::Tag> names{}; // see operation_labels
    std::string typed{};
    bool broadcast{};
    // The finished sentence of an action on listed actors.
    std::optional<protocol::nbt::Tag> success{};
    // The name that a pack gives its enchantment.
    std::optional<protocol::nbt::Tag> enchantment{};
};
} // namespace circuit::view::command_feedback
