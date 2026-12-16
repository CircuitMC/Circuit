// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <utility>

namespace circuit::app {

// Keep the original cadence across short stalls. Beyond the first
// server's limit of 40 full ticks, restart the wall clock schedule.
// A missed deadline never skips an input batch or a simulation step.
constexpr auto next_tick(std::chrono::steady_clock::time_point scheduled,
                         std::chrono::steady_clock::time_point started,
                         std::chrono::steady_clock::duration period = std::chrono::milliseconds(50)) noexcept {
    if ((started - scheduled) / period > 40) scheduled = started;
    return scheduled + period;
}


// A task is counted only after one full simulation and publication cycle.
// Pausing an idle server never cancels an explicit request for work.
class TickControl {
public:
    using Clock = std::chrono::steady_clock;
    enum class Done { none, step, sprint };

    [[nodiscard]] bool frozen() const noexcept { return frozen_; }
    [[nodiscard]] bool sprinting() const noexcept { return sprint_ != 0; }
    [[nodiscard]] std::uint32_t remaining() const noexcept { return steps_ + sprint_; }
    [[nodiscard]] bool should_run(bool active) const noexcept { return remaining() || (!frozen_ && active); }
    [[nodiscard]] float rate() const noexcept { return rate_; }
    [[nodiscard]] Clock::duration period() const noexcept { return period_; }

    void rate(float target) {
        if (!(target >= 1 && target <= 10000)) throw std::invalid_argument("target tick rate out of range");
        rate_ = target;
        period_ = std::chrono::nanoseconds(static_cast<std::int64_t>(1'000'000'000.0 / rate_));
    }

    void freeze(bool frozen) noexcept {
        steps_ = sprint_ = 0;
        frozen_ = frozen;
    }
    bool step(std::uint32_t count) noexcept {
        if (!frozen_ || count == 0 || count > INT32_MAX) return false;
        steps_ = count;
        return true;
    }
    bool cancel_step() noexcept { return std::exchange(steps_, 0) != 0; }
    bool sprint(std::uint32_t count) noexcept {
        if (!count || count > INT32_MAX) return false;
        // Starting a sprint releases the clock for the command tick. A
        // second sprint requested while running restores a running clock.
        resume_frozen_ = frozen_;
        frozen_ = false;
        steps_ = 0;
        sprint_ = count + 1;
        return true;
    }
    bool cancel_sprint() noexcept {
        if (!sprint_) return false;
        sprint_ = 0;
        frozen_ = resume_frozen_;
        return true;
    }
    Done completed() noexcept {
        if (steps_ && !--steps_) return Done::step;
        if (sprint_ && !--sprint_) {
            frozen_ = resume_frozen_;
            return Done::sprint;
        }
        return Done::none;
    }

private:
    bool frozen_{}, resume_frozen_{};
    std::uint32_t steps_{}, sprint_{};
    float rate_{20};
    Clock::duration period_{std::chrono::milliseconds(50)};
};


// One sample spans work on the simulation thread through publication,
// excluding pacing, console input and time spent frozen.
class TickTimes {
public:
    using Duration = std::chrono::steady_clock::duration;

    void record(Duration value) noexcept {
        samples_[next_] = value;
        next_ = (next_ + 1) % samples_.size();
        if (used_ < samples_.size()) ++used_;
    }

    struct Report {
        std::size_t count{};
        double mean_ms{}, p50_ms{}, p95_ms{}, p99_ms{};
    };

    [[nodiscard]] Report report() const {
        if (!used_) return {};
        auto sorted = samples_;
        auto end = sorted.begin() + used_;
        std::sort(sorted.begin(), end);
        const auto ms = [](Duration time) { return std::chrono::duration<double, std::milli>(time).count(); };
        double total{};
        for (auto it = sorted.begin(); it != end; ++it) total += ms(*it);
        const auto quantile = [&](std::size_t p) { return ms(sorted[(p * used_ - 1) / 100]); };
        return {used_, total / static_cast<double>(used_), quantile(50), quantile(95), quantile(99)};
    }

private:
    std::array<Duration, 100> samples_{};
    std::size_t used_{}, next_{};
};

} // namespace circuit::app
