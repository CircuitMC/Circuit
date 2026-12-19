// SPDX-License-Identifier: AGPL-3.0-only
#include "animal_internal.hpp"
#include <circuit/gameplay/animal.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <limits>

namespace circuit::gameplay::animal {

std::expected<TickResult, TimerError> tick(Timers timers, std::optional<std::int32_t> egg_delay) noexcept {
    const auto previous_age = timers.age;
    if (timers.age < 0) ++timers.age;
    else if (timers.age > 0) --timers.age;

    // At either transition to zero age, only animals with NoAI kept
    // their love timer on both servers. Negative values survive unchanged
    // whenever the animal is eligible.
    const auto breeding_age = timers.no_ai ? timers.age : previous_age;
    if (breeding_age != 0) timers.in_love = 0;
    else if (timers.in_love > 0) --timers.in_love;

    // A chick starts counting on its maturity tick. A positive age
    // (breeding cooldown) also permits laying. The signed countdown
    // wraps before the due check, including on a restored minimum value.
    if (timers.egg_lay_time && timers.age >= 0) {
        auto& remaining = *timers.egg_lay_time;
        using Limits = std::numeric_limits<std::int32_t>;
        if (remaining == Limits::min()) remaining = Limits::max();
        else --remaining;
        if (remaining <= 0) {
            if (!egg_delay) return std::unexpected(TimerError::egg_delay_required);
            if (*egg_delay <= 0) return std::unexpected(TimerError::invalid_egg_delay);
            remaining = *egg_delay;
            return TickResult{timers, true};
        }
    }
    if (egg_delay) return std::unexpected(TimerError::unexpected_egg_delay);
    return TickResult{timers, false};
}

bool valid(const Snapshot& before) noexcept {
    return before.timers.no_ai && contracts::valid_animal(before.species, before.timers.egg_lay_time.has_value()) &&
           before.random_state <= LevelRandom::mask;
}

std::uint64_t birth_random(contracts::EntityId id) noexcept {
    return LevelRandom(static_cast<std::int64_t>(id.value)).state();
}

std::optional<Snapshot> initialize(const contracts::SpawnAnimal& spawn, contracts::EntityId id,
                                   contracts::WorldShape shape) noexcept {
    if (spawn.variant > contracts::AnimalVariant::cold ||
        (spawn.variant != contracts::AnimalVariant::temperate && spawn.species == contracts::AnimalSpecies::sheep))
        return std::nullopt;
    if (spawn.natural || spawn.controlled_cow || spawn.mobile_cow ||
        spawn.controlled_livestock || spawn.mobile_livestock) return std::nullopt;
    if (!contracts::within_border(spawn.position) || !shape.contains_position_y(spawn.position.y) ||
        !contracts::valid_animal(spawn.species, spawn.egg_lay_time.has_value()) ||
        id.value == 0 || id.value == std::numeric_limits<std::uint64_t>::max()) return std::nullopt;
    const auto seed = birth_random(id);
    return Snapshot{spawn.species, {spawn.age, spawn.in_love, spawn.egg_lay_time, true}, seed};
}

std::int32_t renew_egg_timer(std::uint64_t& state) noexcept {
    auto rng = LevelRandom::from_state(state);
    const auto delay = 6000 + rng.next_int(6000);
    state = rng.state();
    return delay;
}

std::optional<Advance> advance(const Snapshot& before) noexcept {
    if (!valid(before)) return std::nullopt;
    auto result = tick(before.timers);
    auto state = before.random_state;
    if (!result && result.error() == TimerError::egg_delay_required) {
        // Bounds and frequencies were checked on each target server.
        // The deterministic entity stream belongs to Circuit.
        result = tick(before.timers, renew_egg_timer(state));
    }
    if (!result) return std::nullopt;
    return Advance{{before.species, result->timers, state}, result->laid_egg};
}

} // namespace circuit::gameplay::animal
