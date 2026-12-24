// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/trace.hpp>
#include <bit>

namespace circuit::contracts {

enum class ContainerUse : std::uint8_t {
    bottle_water = 1, bottle_honey = 2, shear_hive = 3, take_water = 4, take_lava = 5,
    take_snow = 6, pour_water = 7, pour_lava = 8, place_snow = 9, evaporate = 10, bottle_breath = 11
};

struct ContainerUseEvent {
    ContainerUse action{};
    std::uint8_t slot{};
    Vec3 at{};
    bool broken{};

    // The sound can start at the player or at the block center. Keep the
    // launch position even when a later command moves or removes the actor.
    // Truncating absolute coordinates preserves the sound packet's eighths
    // on both sides of zero. Only the offsets from the block are packed.
    [[nodiscard]] std::optional<std::uint64_t> payload(BlockPos block) const noexcept {
        if (!within_border(at) || at.y < -4096 || at.y > 4098 || slot < hotbar_first || slot > offhand_slot ||
            action < ContainerUse::bottle_water || action > ContainerUse::bottle_breath ||
            (broken && action != ContainerUse::shear_hive)) return {};
        std::uint64_t bits = static_cast<std::uint8_t>(action) | (std::uint64_t{broken} << 7) | (std::uint64_t{slot} << 8);
        const auto pack = [&](double value, std::int32_t cell, int shift) {
            const auto offset = static_cast<std::int64_t>(value * 4096) - std::int64_t{cell} * 4096;
            if (offset < INT16_MIN || offset > INT16_MAX) return false;
            bits |= std::uint64_t{static_cast<std::uint16_t>(offset)} << shift;
            return true;
        };
        if (!pack(at.x, block.x, 16) || !pack(at.y, block.y, 32) || !pack(at.z, block.z, 48)) return {};
        return bits;
    }
    bool operator==(const ContainerUseEvent&) const = default;
};

[[nodiscard]] inline std::optional<ContainerUseEvent> container_use_data(const TraceRecord& record) noexcept {
    if (record.kind != TraceKind::container_use) return {};
    const auto coord = [&](std::int32_t base, int shift) {
        return base + std::bit_cast<std::int16_t>(static_cast<std::uint16_t>(record.c >> shift)) / 4096.;
    };
    const auto p = record.pos;
    const ContainerUseEvent event{static_cast<ContainerUse>(record.c & 127), static_cast<std::uint8_t>(record.c >> 8),
                                  {coord(p.x, 16), coord(p.y, 32), coord(p.z, 48)}, (record.c & 128) != 0};
    if (event.payload(p) != record.c) return {};
    return event;
}

} // namespace circuit::contracts
