// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/animal.hpp>
#include <circuit/contracts/version.hpp>
#include <cstdint>
#include <expected>
#include <optional>

namespace circuit::gameplay::animal {

// The complete state of these timers between active ticks. Age is
// negative while growing, positive during cooldown and zero otherwise.
// Preserve signed InLove and EggLayTime values, including zero and
// negatives. Chickens have an egg timer. Cows and sheep have none.
struct Timers {
    std::int32_t age{};
    std::int32_t in_love{};
    std::optional<std::int32_t> egg_lay_time{};
    bool no_ai{}; // changes the age used for the love check
    std::uint8_t grazing{}; // remaining turns after a sheep starts eating
    std::uint16_t arrow_fire{}; // active burning turns from any supported source
    bool operator==(const Timers&) const = default;
};

struct TickResult {
    Timers timers;
    bool laid_egg{};
};

enum class TimerError : std::uint8_t {
    egg_delay_required,
    invalid_egg_delay,     // the supplied interval must be positive
    unexpected_egg_delay,
};

// Advance one active tick, including for animals with NoAI. First call
// without a delay. On egg_delay_required, supply a fresh interval and
// retry with the unchanged input. The caller owns the random source and
// applies the successful result once, including any egg drop.
[[nodiscard]] std::expected<TickResult, TimerError>
tick(Timers before, std::optional<std::int32_t> egg_delay = {}) noexcept;

struct Dimensions {
    float width, height;
};

// The callers widen single-precision sizes to double for collision tests.
[[nodiscard]] constexpr std::optional<Dimensions> dimensions(contracts::AnimalSpecies species, std::int32_t age) noexcept {
    const float scale = age < 0 ? 0.5F : 1.0F;
    switch (species) {
    case contracts::AnimalSpecies::chicken: return Dimensions{0.4F * scale, 0.7F * scale};
    case contracts::AnimalSpecies::cow: return Dimensions{0.9F * scale, 1.4F * scale};
    case contracts::AnimalSpecies::sheep: return Dimensions{0.9F * scale, 1.3F * scale};
    case contracts::AnimalSpecies::pig: return Dimensions{0.9F * scale, 0.9F * scale};
    }
    return std::nullopt;
}

// One active animal's timer and random state. The entity header owns
// position and identity. A new id on reload must not reseed this state.
struct Snapshot {
    contracts::AnimalSpecies species{};
    Timers timers;
    std::uint64_t random_state{};
    bool operator==(const Snapshot&) const = default;
};

struct Advance {
    Snapshot after;
    bool laid_egg{};
    bool operator==(const Advance&) const = default;
};

[[nodiscard]] bool valid(const Snapshot&) noexcept;
[[nodiscard]] std::uint64_t birth_random(contracts::EntityId id) noexcept;
[[nodiscard]] std::optional<Snapshot> initialize(const contracts::SpawnAnimal&, contracts::EntityId id,
                                                 contracts::WorldShape shape) noexcept;
// Invalid state has no successor. The caller commits both the successor
// and any egg once, only when the entire operation succeeds.
[[nodiscard]] std::optional<Advance> advance(const Snapshot&) noexcept;

} // namespace circuit::gameplay::animal
