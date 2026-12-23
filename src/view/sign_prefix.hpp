// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/runtime/engine.hpp>
#include <array>
#include <map>
#include <optional>
#include <span>

namespace circuit::view {
// Sign locks are transient. Only actual text changes and newly placed
// blocks require a full snapshot. Later writes supersede each face
// independently and removals cancel both.
class SignEdits {
    using Cell = std::pair<contracts::DimensionId, contracts::BlockPos>;
    struct Face {
        const contracts::PlayerSignUpdate* update{};
        std::optional<bool> glowing{};
        std::optional<std::uint8_t> color{};
    };
    struct Expected {
        std::array<Face, 2> faces{};
        std::optional<contracts::PlayerKey> editor{};
        std::optional<bool> waxed{};
        bool required{};
        bool hanging{};
    };
    std::map<Cell, Expected> changed_;
public:
    void block(Cell, gameplay::BlockState previous, gameplay::BlockState current);
    void inspect(const contracts::Command&, std::span<const contracts::TraceRecord>);
    void verify(const runtime::CommandPrefix&) const;
};
} // namespace circuit::view
