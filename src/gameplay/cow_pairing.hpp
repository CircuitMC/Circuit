// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/entity/uuid.hpp>
#include <circuit/gameplay/animal.hpp>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <variant>

namespace circuit::gameplay::animal {

struct BreedCandidate {
    entity::Uuid uuid;
    contracts::Vec3 position;
    Timers timers;
    contracts::AnimalSpecies species{contracts::AnimalSpecies::cow};
};
using Cow = BreedCandidate;

struct Courtship {
    entity::Uuid target;
    std::uint8_t elapsed{};
    bool operator==(const Courtship&) const = default;
};

struct Calving {
    entity::Uuid initiator, target;
    contracts::Vec3 position;
    Timers calf;
    std::int32_t cooldown;
    bool drop_experience;
};

struct CowTurn {
    bool evaluate{};
    bool do_mob_loot{};
};

using Pairing = std::variant<std::monostate, Courtship, Calving>;
enum class PairingError { invalid_cow, duplicate_identity, unsupported_group, conflicting_counters, invalid_courtship };

// One active tick before the initiator's timer update. The caller supplies
// the decision schedule and up to two nearby cows in encounter order on
// level ground. Courtship is local to that activation and resets on reload.
// A monostate clears the target. On birth, set both parents' age to
// cooldown and love to zero before their remaining ordinary ticks.
[[nodiscard]] std::expected<Pairing, PairingError>
pair_cow(const Cow& cow, std::span<const Cow> others, std::optional<Courtship> prior, CowTurn turn) noexcept;

// Larger groups use the same distance, encounter order and retention
// rules as an extension of the measured one- and two-peer cases.
[[nodiscard]] std::expected<Pairing, PairingError>
pair_herd(const Cow& cow, std::span<const Cow> others, std::optional<Courtship> prior, CowTurn turn);

} // namespace circuit::gameplay::animal
