// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/components.hpp>

namespace circuit::gameplay {

// Only the custom name survives transfer from a tag or egg. Keep the
// original component bytes, including formatting and translated children.
// Visibility can be set on an unnamed mob. A tag also forces persistence,
// whereas an egg carrying the same text does not.
struct AnimalName {
    static constexpr std::uint16_t custom_name = 5;
    contracts::ComponentPatch text{};
    bool visible{};
    bool persistent{};

    [[nodiscard]] bool present() const noexcept { return visible || persistent || !text.empty(); }
    [[nodiscard]] static bool valid_text(const contracts::ComponentPatch&);
    bool operator==(const AnimalName&) const = default;
};

} // namespace circuit::gameplay
