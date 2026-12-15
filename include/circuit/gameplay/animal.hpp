// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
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

} // namespace circuit::gameplay::animal
