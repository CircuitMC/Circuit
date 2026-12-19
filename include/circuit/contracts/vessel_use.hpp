// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/trace.hpp>

namespace circuit::contracts {

enum class VesselUse : std::uint8_t {
    fill_bottle = 1, empty_bottle = 2, take_water = 3, take_lava = 4, take_snow = 5,
    pour_water = 6, pour_lava = 7, pour_snow = 8, mud = 9,
    wash_dye = 10, wash_banner = 11, wash_box = 12
};

struct VesselUseEvent {
    VesselUse action{};
    std::uint8_t slot{};

    [[nodiscard]] constexpr std::uint64_t payload() const noexcept {
        return static_cast<std::uint8_t>(action) | (std::uint64_t{slot} << 8);
    }
    bool operator==(const VesselUseEvent&) const = default;
};

[[nodiscard]] constexpr std::optional<VesselUseEvent> vessel_use_data(const TraceRecord& record) noexcept {
    if (record.kind != TraceKind::vessel_use || (record.c >> 16)) return {};
    const auto slot = static_cast<std::uint8_t>(record.c >> 8);
    const auto action = static_cast<VesselUse>(record.c & 255);
    if (slot < hotbar_first || slot > offhand_slot || action < VesselUse::fill_bottle || action > VesselUse::wash_box)
        return {};
    return VesselUseEvent{action, slot};
}

} // namespace circuit::contracts
