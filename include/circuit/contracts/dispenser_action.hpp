// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/trace.hpp>
#include <optional>
#include <utility>

namespace circuit::contracts {

enum class DispenserAction : std::uint8_t {
    mud = 1, pour_water = 2, pour_lava = 3, place_snow = 4, shear_hive = 5, charge_anchor = 6, evaporate = 7, place_shulker = 8
};

// Mud splashes originate above the dispenser. The other cues play
// at the center of the affected block. No player hand is involved.
[[nodiscard]] constexpr std::optional<DispenserAction> dispenser_action(const TraceRecord& record) noexcept {
    if (record.kind != TraceKind::dispenser_action || record.key.phase != Phase::block_ticks ||
        record.b || record.c || record.a < std::to_underlying(DispenserAction::mud) ||
        record.a > std::to_underlying(DispenserAction::place_shulker)) return {};
    return static_cast<DispenserAction>(record.a);
}

// A later hit can damage or remove the equipped item in this same
// step. The sound uses the item and the position at assignment time.
struct DispensedEquipment {
    Vec3 feet;
    ItemStack item;
    bool operator==(const DispensedEquipment&) const = default;
};

inline constexpr std::uint64_t mob_equipment_flag = 1ULL << 32;

[[nodiscard]] inline bool dispensed_mob_equipment(const TraceRecord& cue, const DispensedEquipment& worn) noexcept {
    return cue.kind == TraceKind::dispensed_equipment && cue.key.phase == Phase::block_ticks &&
           cue.a && cue.a != UINT64_MAX && !cue.b && (cue.c ^ mob_equipment_flag) < 6 &&
           !worn.item.empty() && worn.item.count == 1 && finite(worn.feet);
}

[[nodiscard]] inline bool dispensed_equipment_pair(const TraceRecord& slot, const TraceRecord& cue,
                                                   const DispensedEquipment& worn) noexcept {
    if (cue.kind != TraceKind::dispensed_equipment || cue.key.phase != Phase::block_ticks ||
        slot.kind != TraceKind::player_slot_changed || cue.dimension != slot.dimension ||
        slot.a != cue.a || slot.b != cue.b || slot.key.seq == UINT32_MAX ||
        !((cue.c >= 5 && cue.c <= 8) || (cue.c >= hotbar_first && cue.c <= offhand_slot) ||
          (cue.c >= extra_equipment_first && cue.c < extra_equipment_first + extra_equipment_slots &&
           worn.item.components.protocol() == 772)) ||
        worn.item.empty() || worn.item.count != 1 || !finite(worn.feet)) return false;
    auto next = slot.key;
    ++next.seq;
    return next == cue.key && slot.c == ((cue.c << 48) | pack_stack(worn.item));
}

} // namespace circuit::contracts
