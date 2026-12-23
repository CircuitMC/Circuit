// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "checkpoint_format.hpp"
#include <circuit/gameplay/world_types.hpp>

namespace circuit::storage::detail {

// The marker that a living species contributes to every checkpoint or
// column holding it: one flag, or one bit of the equipment mask. This is
// the only place that relates a species to its marker. The writer, the
// reader and the prerequisites in CheckpointFormat::valid() all ask it.
struct SpeciesMarker {
    bool CheckpointFormat::*flag{};
    std::uint64_t equipment{};

    [[nodiscard]] explicit operator bool() const noexcept { return flag || equipment; }
    void set(CheckpointFormat& format) const noexcept {
        if (flag) format.*flag = true;
        format.equipment |= equipment;
    }
    [[nodiscard]] bool in(const CheckpointFormat& format) const noexcept {
        return (flag && format.*flag) || (format.equipment & equipment);
    }
};

// Empty for every kind that is not a living creature with shared records.
[[nodiscard]] SpeciesMarker species_marker(gameplay::EntityKind kind) noexcept;

// Whether an entity of this kind can carry the record in its saved form.
[[nodiscard]] bool carries(const gameplay::Entity& body, SharedRecord record) noexcept;

} // namespace circuit::storage::detail
