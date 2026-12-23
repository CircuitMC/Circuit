// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/command_storage.hpp>
#include <circuit/contracts/stored_placement.hpp>
#include <circuit/gameplay/scoreboard.hpp>

namespace circuit::gameplay {
class RuleContext;

// One typed storage assignment or branch edit. An absent result rejects the
// projection. Return the original saved compound for a no-op. The
// older protocol can have a different active iteration order.
struct NumberWrite {
    contracts::StorageValue saved;
    std::optional<contracts::StorageValue> live{};
    bool operator==(const NumberWrite&) const = default;
};
using StorageWriter = std::optional<NumberWrite> (*)(const contracts::StorePath&, const contracts::StorageValue&,
                                                       std::int32_t result, bool modern);

// The first five outcomes deliver a result to every destination, even
// when the command failed. The remaining two never publish assignments.
enum class PlacementStatus : std::uint8_t {
    placed = 0, unchanged = 1, unloaded = 2, outside = 3, too_many = 4, unavailable = 5, capacity = 6
};

struct PlacementResult {
    PlacementStatus status{PlacementStatus::unavailable};
    std::uint32_t changed{};
    std::int32_t limit{};
    // One entry per storage target, including a null slot for a no-op or inactive arm.
    // Score writes use the original keys and the result below.
    std::vector<std::optional<NumberWrite>> storage{};
    // Framed loot uses the same ordered callbacks. A successful command
    // can have zero accepted stacks, unlike a successful placement.
    contracts::ItemStack single{};
    [[nodiscard]] bool assigned() const noexcept { return status <= PlacementStatus::too_many; }
    [[nodiscard]] std::int32_t value(bool success) const noexcept {
        return static_cast<std::int32_t>(success ? status == PlacementStatus::placed : changed);
    }
    [[nodiscard]] bool matches(const contracts::StoredPlacement& command) const noexcept {
        const auto cells = command.volume();
        if (!cells || changed > (command.loot ? contracts::StoredPlacement::max_cells : cells) ||
            status > PlacementStatus::capacity) return false;
        if (command.loot) {
            if ((status != PlacementStatus::placed && changed) || ((changed == 1) != !single.empty())) return false;
        } else if (single != contracts::ItemStack{}) return false;
        if (cells > contracts::StoredPlacement::max_cells &&
            (changed || status == PlacementStatus::placed || status == PlacementStatus::unchanged)) return false;
        if (!assigned()) return storage.empty();
        if (!command.loot && (status == PlacementStatus::placed) != (changed != 0)) return false;
        std::size_t paths{};
        for (const auto& store : command.stores) {
            if (!std::holds_alternative<contracts::StorePath>(store.target)) continue;
            if (paths == storage.size() || (!store.active(value(false)) && storage[paths])) return false;
            ++paths;
        }
        return storage.size() == paths;
    }
    bool operator==(const PlacementResult&) const = default;
};

// Shared by all admissions and frozen prefixes of the same tick.
struct PlacementBudget {
    std::size_t cells{contracts::StoredPlacement::max_cells};
    std::size_t targets{contracts::StoredPlacement::max_targets};
    std::size_t storage{64}, bytes{CommandStore::max_bytes};
};

[[nodiscard]] PlacementResult apply_stored_placement(RuleContext&, std::uint64_t admission,
    const contracts::StoredPlacement&, Scoreboard&, CommandStore&, PlacementBudget&, StorageWriter);
} // namespace circuit::gameplay
