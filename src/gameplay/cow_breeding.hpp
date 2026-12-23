// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "cow_pairing.hpp"
#include <circuit/gameplay/context.hpp>
#include <expected>
#include <optional>
#include <span>

namespace circuit::gameplay::animal {
[[nodiscard]] std::uint8_t collar_color(std::uint8_t, std::uint8_t, std::uint64_t& state, const GameData*);


// A proposal owns all changed fields. No borrowed reference can become
// stale while the entities it creates are being inserted.
struct Birth {
    contracts::EntityId partner;
    AnimalPayload partner_after;
    Entity calf{EntityKind::cow};
    std::optional<Entity> orb{};
    std::optional<contracts::PlayerKey> breeder{};
};

struct CowUpdate {
    AnimalPayload after;
    std::uint64_t own_random;
    std::optional<Birth> birth{};
    bool laid_egg{};
};

enum class CowError { invalid, unsupported, duplicate, unavailable, exhausted };

[[nodiscard]] bool valid_breeding_activity(const EntityHeader&, const AnimalPayload&, bool floating = false) noexcept;
[[nodiscard]] bool valid_cow_activity(const EntityHeader&, const AnimalPayload&) noexcept;

// The movement profile requires a complete body footprint on a dry,
// level floor. The command must check it before reserving an identity.
[[nodiscard]] bool can_place_mobile_animal(RuleContext&, contracts::Vec3, contracts::AnimalSpecies);

[[nodiscard]] inline bool can_place_mobile_cow(RuleContext& ctx, contracts::Vec3 position) {
    return can_place_mobile_animal(ctx, position, contracts::AnimalSpecies::cow);
}

// Damage can be applied by a projectile root before or after this
// animal's turn. Neither call advances the animal's tick.
[[nodiscard]] bool accepts_arrow(const Entity&) noexcept;
[[nodiscard]] bool sting_creature(RuleContext&, const Entity& pufferfish, EntityId victim);
void hit_snowball_animal(RuleContext&, const Entity& ball, EntityId victim, contracts::Vec3 impact);
[[nodiscard]] bool hit_arrow_animal(RuleContext&, const Entity& arrow, EntityId victim, contracts::Vec3 impact, int damage);

// One eligible turn. Supply willing adult neighbors in actual encounter
// order and the zero-based slot of this actor in the opening census.
// Unloaded actors and waiting returns must not be supplied as candidates.
[[nodiscard]] std::expected<CowUpdate, CowError>
plan_cow_turn(const Entity& self, std::span<const Entity* const> others, std::uint64_t slot, bool do_mob_loot);

[[nodiscard]] std::expected<CowUpdate, CowError>
plan_breed_turn(const Entity& self, std::span<const Entity* const> others, std::uint64_t slot,
                bool do_mob_loot, const GameData* data = nullptr);

// Call once before the initiator's ordinary timer update in a serial root.
// The ordered tick list must be sealed before any birth can enter the world.
[[nodiscard]] std::expected<void, CowError>
advance_breeding(RuleContext& ctx, contracts::EntityId id, std::uint64_t slot, contracts::Tick started);

[[nodiscard]] inline std::expected<void, CowError>
advance_cow(RuleContext& ctx, contracts::EntityId id, std::uint64_t slot, contracts::Tick started) {
    const auto* self = ctx.peek_entity(id);
    if (!self || self->kind != EntityKind::cow) return std::unexpected(CowError::invalid);
    return advance_breeding(ctx, id, slot, started);
}

// Caller-owned motion between proposals. Checkpoint continuity requires
// this exact state and the matching animal record, even if the local ID
// has changed. Neither a default object nor a different owner can resume.
struct CowSteering {
    entity::Uuid owner;
    entity::Uuid target;
    contracts::Tick observed{};
    float yaw{};
    std::optional<contracts::BlockPos> waypoint{};
    bool operator==(const CowSteering&) const = default;
};

[[nodiscard]] bool matches_steering(const Entity&, const CowSteering&, contracts::WorldShape);


// Internal serial-root entry for the dry level approach. A successful
// caller must store the returned steering alongside the actor. Rejections
// leave the previous record and its steering untouched.
[[nodiscard]] std::expected<CowSteering, CowError>
advance_mobile_cow(RuleContext&, contracts::EntityId, std::uint64_t slot, contracts::Tick started, CowSteering);

} // namespace circuit::gameplay::animal
