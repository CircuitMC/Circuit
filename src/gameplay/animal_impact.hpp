// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {
// Capture the actual point of contact. A later turn may displace or
// remove the animal before the frame reaches an observer.
inline void arrow_sound_origin(RuleContext& ctx, const Entity& body, contracts::Vec3 at, bool lethal, bool protected_hit,
                        std::uint32_t source = 0) {
    const auto eighths = [](double v) { return static_cast<std::uint32_t>(static_cast<std::int32_t>(8 * v)); };
    const auto pair = [](std::uint32_t a, std::uint32_t b) { return (std::uint64_t{a} << 32) | b; };
    const auto species = animal_species(body.kind);
    const auto flags = static_cast<std::uint32_t>(species.value_or(contracts::AnimalSpecies{})) |
                       (lethal ? 256U : 0U) | (species && body.animal().timers.age < 0 ? 512U : 0U) |
                       (protected_hit ? 1024U : 0U) | source;
    ctx.record(TraceKind::animal_arrow_sound, contracts::block_of(at), body.id.value,
               pair(eighths(at.x), eighths(at.z)), pair(eighths(at.y), flags));
}
} // namespace circuit::gameplay::detail
