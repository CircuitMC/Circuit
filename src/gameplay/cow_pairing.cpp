// SPDX-License-Identifier: AGPL-3.0-only
#include "cow_pairing.hpp"
#include <set>

namespace circuit::gameplay::animal {
namespace {
// On both releases the first observed birth was on active tick 58,
// 57 intervals after selection. The caller controls which ticks evaluate.
constexpr std::uint8_t minimum_elapsed = 57;
constexpr double birth_distance = 3.0;

bool valid_candidate(const BreedCandidate& cow) {
    return cow.uuid != entity::Uuid{} && contracts::within_border(cow.position) &&
           contracts::valid_animal(cow.species, cow.timers.egg_lay_time.has_value());
}

bool conflicting(const Cow& cow) {
    // Artificially setting positive love during growth or cooldown has
    // separate behavior. Keep these observations outside this rule.
    return cow.timers.age != 0 && cow.timers.in_love > 0;
}

double distance_squared(const Cow& a, const Cow& b) {
    const auto dx = a.position.x - b.position.x;
    const auto dz = a.position.z - b.position.z;
    return dx * dx + dz * dz;
}

std::expected<Pairing, PairingError>
select_partner(const Cow& cow, std::span<const Cow> others, std::optional<Courtship> prior, CowTurn turn) noexcept {
    if (!valid_candidate(cow)) return std::unexpected(PairingError::invalid_cow);
    if (conflicting(cow)) return std::unexpected(PairingError::conflicting_counters);
    if (others.size() == 2 && others.front().uuid == others.back().uuid)
        return std::unexpected(PairingError::duplicate_identity);
    if (prior && (prior->target == entity::Uuid{} || prior->target == cow.uuid || prior->elapsed > minimum_elapsed))
        return std::unexpected(PairingError::invalid_courtship);

    const Cow* nearest = nullptr;
    const Cow* partner = nullptr;
    for (const auto& other : others) {
        if (!valid_candidate(other) || other.species != cow.species) return std::unexpected(PairingError::invalid_cow);
        if (other.uuid == cow.uuid) return std::unexpected(PairingError::duplicate_identity);
        if (other.position.y != cow.position.y) return std::unexpected(PairingError::unsupported_group);
        if (conflicting(other)) return std::unexpected(PairingError::conflicting_counters);
        if (other.timers.in_love <= 0) continue;
        if (prior && prior->target == other.uuid) partner = &other;
        if (!nearest || distance_squared(cow, other) < distance_squared(cow, *nearest)) nearest = &other;
    }
    if (cow.timers.no_ai || cow.timers.age != 0) return Pairing{};
    if (!prior || !partner) {
        if (!turn.evaluate || cow.timers.in_love <= 0 || !nearest) return Pairing{};
        return Courtship{nearest->uuid};
    }

    // Once paired, clearing only the initiator's love did not cancel the
    // birth. Moving the target away delayed completion without losing time.
    if (prior->elapsed < minimum_elapsed) ++prior->elapsed;
    if (!turn.evaluate || prior->elapsed < minimum_elapsed ||
        distance_squared(cow, *partner) >= birth_distance * birth_distance)
        return *prior;
    return Calving{cow.uuid, partner->uuid, cow.position, Timers{.age = -24000}, 6000, turn.do_mob_loot};
}
} // namespace

std::expected<Pairing, PairingError>
pair_cow(const Cow& cow, std::span<const Cow> others, std::optional<Courtship> prior, CowTurn turn) noexcept {
    if (others.size() > 2) return std::unexpected(PairingError::unsupported_group);
    return select_partner(cow, others, prior, turn);
}

std::expected<Pairing, PairingError>
pair_herd(const Cow& cow, std::span<const Cow> others, std::optional<Courtship> prior, CowTurn turn) {
    if (others.size() > 2) {
        std::set<entity::Uuid> identities;
        for (const auto& other : others) {
            if (!identities.insert(other.uuid).second) return std::unexpected(PairingError::duplicate_identity);
        }
    }
    return select_partner(cow, others, prior, turn);
}
} // namespace circuit::gameplay::animal
