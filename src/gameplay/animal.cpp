// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/animal.hpp>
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

} // namespace circuit::gameplay::animal
